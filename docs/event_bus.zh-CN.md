# NovaInfra EventBus 模块文档

[English](event_bus.md) | **简体中文**

`NovaInfra::EventBus` 是进程内的类型安全事件分发器。它不创建自己的 worker，异步事件交给通过
`EventBusOptions::executor` 注入的调度器执行，可以是 `NovaInfra::ThreadPool`，也可以是应用已有的执行器。

## 模块架构

```mermaid
flowchart LR
    Publisher[发布者]
    API[EventBus 类型 API]
    State[共享 State]
    Channel[按 type_index 分组的 Channel]
    Snapshot[订阅快照]
    Sync[同步回调]
    Queue[异步 FIFO lane]
    Executor[外部 Executor]
    Error[错误处理与统计]

    Publisher --> API --> State --> Channel
    Channel --> Snapshot
    Snapshot --> Sync
    Snapshot --> Queue --> Executor
    Sync --> Error
    Executor --> Error
```

`EventBus` 的公共模板 API 把事件类型映射为 `type_index`，内部用类型擦除的 payload 和回调保存
订阅。每种事件类型有独立的 Channel，保存订阅列表、异步队列和调度标记，所以不同事件类型可以并行
处理，同一类型内保持 FIFO。

### 组件职责与数据流

- `EventBus` 负责模板类型检查、发布入口和生命周期管理。
- `Subscription` 持有共享 Slot。析构或 `cancel()` 清除 Slot 的 active 标记，并等待该订阅正在其他线程执行的回调结束；回调路径只做两次原子计数，不取总线锁。
- `State` 保护 Channel、队列、统计和关闭状态；发布时复制订阅快照，回调在释放内部锁后执行。
- 同步发布直接在发布线程依次调用快照中的回调；异步发布把 payload 和快照封装为任务，交给注入的 executor。
- executor 接收的任务类型是 `EventTask`，EventBus 不要求它是 ThreadPool。

### 并发、生命周期与失败处理

异步队列容量只统计等待中的事件，不包含正在执行的回调。队列满时的行为由 `EventBusOptions` 决定：立即拒绝
（默认）、带超时的阻塞，或丢弃新事件。异步事件在入队时固定订阅快照，入队后新增的订阅者收不到该事件。

每个 Channel 同一时刻最多由一个 drain 任务负责（用递增编号识别，过期任务直接返回）。一个 drain 任务
最多连续处理 `maxDrainBatch` 个事件，之后把 Channel 交给新的 executor 任务，让其他事件类型和其他任务
也能用上 worker。executor 拒绝交接时，当前任务继续处理，事件不会丢失。

关闭时先停止接收新事件。`DRAIN` 保留已接受的事件并等待 Channel 排空，`DISCARD` 清除尚未执行的任务。
关闭期间的回调异常交给 `onError`，不影响同一事件的其他订阅者。不能在总线回调中对同一总线执行阻塞式
`shutdown(DRAIN)`，否则会等待自己。

### 依赖边界

EventBus 依赖 `NovaInfra::Core` 和线程库，executor 由应用注入。它不依赖 ThreadPool、Logger 或
StateMachine；应用可以在事件回调里调用这些模块，组合关系由应用持有和管理。

## 快速开始

```cpp
#include <novainfra/event_bus/event_bus.h>

struct UserCreated { int id = 0; };

int main()
{
    novainfra::eventbus::EventBus bus;
    int received = 0;
    auto subscription = bus.subscribe<UserCreated>([&received](const UserCreated &event) {
        received = event.id;
    });
    auto report = bus.publish(UserCreated{7});
    return report.delivered == 1 && received == 7 ? 0 : 1;
}
```

订阅句柄是只能移动的 RAII 对象，析构或调用 `cancel()` 都会取消订阅。发布时按注册顺序执行订阅快照，
回调不在总线内部锁中运行。`cancel()` 返回后不会再有新的回调开始，其他线程上正在执行的该订阅回调
也已结束，所以可以直接销毁回调捕获的对象：

```cpp
class Listener {
public:
    explicit Listener(EventBus &bus)
        : subscription_(bus.subscribe<UserCreated>([this](const UserCreated &e) { onCreated(e); })) {}
    // ~Subscription() 等待正在运行的 onCreated() 结束，之后 this 才被销毁。
    // 订阅应声明为最后一个成员，使它最先析构。
private:
    void onCreated(const UserCreated &);
    Subscription subscription_;
};
```

在订阅自己的回调里调用 `cancel()` 会立即返回，不会等待自己。如果该订阅的回调也要获取某个锁，
就不要在持有这个锁时调用 `cancel()`，否则会死锁。

同步回调或错误处理器可以销毁所属的总线；当前发布调用会保留内部状态，把已有的订阅快照执行完。

## 异步发布和背压

```cpp
#include <novainfra/event_bus/event_bus.h>
#include <novainfra/thread_pool/thread_pool.h>
#include <utility>

struct UserCreated { int id = 0; };

int main()
{
    using namespace novainfra::eventbus;
    novainfra::threadpool::ThreadPool pool({4, 1024, {}, {}});
    EventBusOptions options;
    options.queueCapacity = 256;
    options.executor = [&pool](EventTask task) { return pool.tryPost(std::move(task)); };
    EventBus bus(options);
    auto subscription = bus.subscribe<UserCreated>([](const UserCreated &) {});

    auto status = bus.publishAsync(UserCreated{8});
    auto immediate = bus.tryPublishAsync(UserCreated{9});
    bus.shutdown(ShutdownMode::DRAIN);
    pool.shutdown();
    return status == AsyncPublishStatus::ACCEPTED && immediate == AsyncPublishStatus::ACCEPTED &&
           bus.stats().delivered == 2 ? 0 : 1;
}
```

队列容量统计所有待处理事件，不包含正在执行的回调。`QueueFullPolicy` 默认为 `REJECT`：队列满时立即返回
`QUEUE_FULL`，由调用方决定重试、降级还是丢弃。`BLOCK` 最多等待 `blockTimeout`（默认 5 秒，`kWaitForever`
表示无限等待），超时返回 `TIMEOUT`。在 executor 的 worker 里阻塞，可能占住 drain 任务需要的 worker，
所以不建议在线程池任务中使用 BLOCK。`DROP_NEWEST` 丢弃新事件并返回 `DROPPED`。`tryPublishAsync`
从不阻塞。

| 返回值 | 含义 |
| --- | --- |
| `ACCEPTED` | 事件已接受，之后一定会投递（或在 `DISCARD` 关闭时计入 dropped） |
| `NO_SUBSCRIBERS` / `NO_EXECUTOR` / `STOPPED` | 未接受 |
| `QUEUE_FULL` / `TIMEOUT` / `DROPPED` | 背压，未接受 |
| `EXECUTOR_REJECTED` | executor 拒绝了 drain 任务，本事件未接受 |

只有 executor 接受了 drain 任务（或该类型已有 drain 任务在负责）时才返回 `ACCEPTED`。executor 拒绝时，
本次发布的事件会从队列中撤回；其他线程在此期间已被接受的事件仍留在队列中，下一次任意类型的
`publishAsync` 或 `shutdown(DRAIN)` 会重新提交 drain 任务。`stats().accepted` 只统计返回 `ACCEPTED` 的事件；
`delivered`/`failed` 统计的是回调次数，一个事件有多个订阅者时会计多次。

每个事件类型有独立的 FIFO lane，不同事件类型可以并行。异步事件在入队时取得订阅快照，之后新增
的订阅者收不到已经入队的事件。

## 错误和关闭

回调异常不影响同一事件的其他订阅者。`EventBusOptions::onError` 接收事件类型、订阅 ID 和
`exception_ptr`；没有配置处理器时向 `stderr` 输出诊断，统计信息照常保留。

`shutdown(DRAIN)` 停止接收新提交并排空已接受的事件，`shutdown(DISCARD)` 丢弃尚未开始的事件。关闭后，
同步 `publish` 抛出 `std::runtime_error`，异步发布返回 `STOPPED`。不能在目标总线的回调中调用它的
`shutdown(DRAIN)`，经由其他总线嵌套调用也不行，这种情况会抛出 `std::logic_error`。

`shutdown(DRAIN)` 会等待异步队列排空。生产环境应在销毁外部执行器之前显式调用它，并保证 executor 的
生命周期覆盖整个关闭过程。如果队列里还有之前被 executor 拒绝调度的事件，`shutdown(DRAIN)` 会重新提交
一次；再次被拒绝就丢弃这些事件并计入 dropped，不会无限等待。

总线不提供字符串主题、持久化、重放或跨进程传输。需要这些能力时，应在边界层实现序列化并接入消息代理。

## 构建与测试

```bash
cmake --preset linux-ninja-debug
cmake --build --preset build-linux-ninja-debug -j2
ctest --test-dir build/linux-ninja-debug -R '^EventBus' --output-on-failure
```

基准通过 `-DNOVAINFRA_EVENT_BUS_BUILD_BENCHMARKS=ON` 构建。

异步投递计数在一个事件的所有回调完成后才更新，回调执行期间 `stats()` 可能还没计入当前事件，排空后计数完整。队列丢弃、执行器拒绝和订阅清理都在锁外释放用户载荷和回调捕获。

基准覆盖 1 个和 8 个订阅者的同步发布；启用 ThreadPool 模块时，还会测试异步 CPU 回调在 8/1024 两种容量和三种背压策略下的表现，报告被接受事件的吞吐量、拒绝/丢弃数、逐事件延迟和进程峰值 RSS。
