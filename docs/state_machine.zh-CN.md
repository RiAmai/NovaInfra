# NovaInfra StateMachine 模块文档

[English](state_machine.md) | **简体中文**

`NovaInfra::StateMachine` 基于 Boost.SML，支持 typed event、编译期转移表、层级状态、正交区域、历史状态、事件延迟和终止状态。NovaInfra 另外提供 `StateMachineRuntime`：事件先进入有界 FIFO 队列，再由外部 executor 串行处理。Runtime 不拥有传入的状态机对象，调用方必须保证状态机比 Runtime 活得久。

状态机本身不创建线程。单线程场景直接调用 `process_event()`，跨线程或异步 I/O 场景使用 `StateMachineRuntime::post()`。

## 模块架构

```mermaid
flowchart LR
    Event[Typed event]
    Runtime[StateMachineRuntime]
    Queue[有界 FIFO 队列]
    Executor[外部 Executor]
    Drain[唯一 drain 任务]
    Machine[Boost.SML StateMachine]
    Callbacks[guard / action / entry / exit]
    Observe[ProcessReport / 错误回调]

    Event --> Runtime --> Queue
    Queue --> Drain
    Runtime -.可选调度.-> Executor --> Drain
    Drain --> Machine --> Callbacks
    Machine --> Observe
```

### 组件职责与数据流

`StateMachine<Definition, Policies...>` 是 Boost.SML 状态机的统一别名。Definition 返回编译期转移表，事件、
状态、guard 和 action 都用 C++ 类型表达，依赖对象在构造状态机时注入。状态机本体只维护当前状态、
执行转移，不拥有线程或异步队列。

`StateMachineRuntime` 不拥有 Machine，只保存它的引用和事件任务。`post()` 把事件值移入类型擦除的任务，
放进有界 FIFO。配置了 executor 时，同一时刻只提交一个 drain 任务，由它串行调用 `process_event()`，所以
同一台状态机不会并发处理事件。一个 drain 任务最多连续处理 `maxDrainBatch`（默认 64）个事件，之后把
队列交给新的 executor 任务，让出 worker；executor 拒绝交接时，当前任务继续处理。没有 executor 时，
由 `poll()` 在调用线程执行同一套 drain 逻辑（不受 `maxDrainBatch` 限制，用 `poll(maxEvents)` 控制）。

### 并发、生命周期与失败处理

Runtime 的生命周期状态有 `RUNNING`、`STOPPING`、`STOPPED` 和 `FAILED`。队列满时可选 BLOCK（最多等待
`blockTimeout`，超时返回 `TIMEOUT`）、REJECT（默认）或 DROP_NEWEST。executor 拒绝 drain 任务时，
本次 `post()` 的事件不被接受，返回 `EXECUTOR_REJECTED`，Runtime 仍保持 RUNNING；之前已接受的事件留在
队列中，由下一次 `post()`、`waitIdle()` 或 `shutdown(DRAIN)` 重新调度。`shutdown(DRAIN)` 处理已接受的事件，
`shutdown(DISCARD)` 清除尚未开始的事件，`waitIdle()` 等待队列和 drain 任务结束。`shutdown()` 本身不等待执行中的事件。

析构时丢弃待处理事件，等正在运行的 drain 结束后才返回；之后才执行的、尚未开始的 executor 闭包也不会访问 Machine。不能在本 Runtime 的事件回调或观察回调中析构 Runtime，否则会调用 `std::terminate()`。没有 executor 时，DRAIN 之后需要继续调用 `poll()`，队列中还有事件时状态保持 STOPPING。事件可以是只能移动的类型，队列清理时载荷在锁外析构。

guard、action、entry 或 exit 回调抛出异常时，Runtime 调用 `onError`，清空剩余队列并进入 FAILED。未匹配的
事件通过 `onUnhandledEvent` 观察，处理结果通过 `onProcessed` 观察。回调异常在 Runtime 内部捕获，不会传播到 executor。

### 依赖边界

StateMachine 依赖 `NovaInfra::Core` 和 vendored Boost.SML，Runtime 的线程调度完全由调用方注入。它可以接入
`NovaInfra::ThreadPool` 或其他 executor，但不直接依赖它们，也不创建自己的 worker。

## 快速开始

状态和事件使用类型表示，事件数据直接放在事件对象中，不使用 `std::any`：

```cpp
#include <novainfra/state_machine/state_machine.h>
#include <cassert>
#include <string>

struct Disconnected {};
struct Connecting {};
struct Connected {};
struct Connect {};
struct ConnectedReply { std::string peer; };

struct ConnectionMachine {
    auto operator()() const {
        using namespace novainfra::statemachine;
        const auto valid = [](const ConnectedReply& reply) {
            return !reply.peer.empty();
        };
        return make_transition_table(
            *state<Disconnected> + event<Connect> = state<Connecting>,
            state<Connecting> + event<ConnectedReply>[valid] = state<Connected>);
    }
};

novainfra::statemachine::StateMachine<ConnectionMachine> machine;
machine.process_event(Connect{});
machine.process_event(ConnectedReply{"sensor-01"});
assert(machine.is(novainfra::statemachine::state<Connected>));
```

action 和 guard 可以通过依赖注入拿到业务对象：

```cpp
struct Metrics { void connected() {} };

struct Definition {
    auto operator()() const {
        using namespace novainfra::statemachine;
        return make_transition_table(
            *state<Disconnected> + event<Connect> / [](Metrics& metrics) {
                metrics.connected();
            } = state<Connecting>);
    }
};

Metrics metrics;
novainfra::statemachine::StateMachine<Definition> machine{metrics};
```

`process_event()` 返回 `true` 表示当前状态图处理了该事件，返回 `false` 表示没有匹配的转移。状态机在构造时进入初始状态，初始状态在转移表中用 `*state<T>` 标记。

## 异步运行时

多个线程可以安全地向 Runtime 投递事件，但一台状态机同一时刻只有一个 drain 任务在执行：

```cpp
#include <novainfra/state_machine/runtime.h>

novainfra::statemachine::RuntimeOptions options;
options.capacity = 256;
options.queueFullPolicy = novainfra::statemachine::QueueFullPolicy::REJECT;
options.executor = [&pool](novainfra::statemachine::EventTask task) {
    return pool.tryPost(std::move(task));
};

novainfra::statemachine::StateMachineRuntime runtime(machine, options);
runtime.post(Connect{});
runtime.post(ConnectedReply{"sensor-01"});
runtime.shutdown(novainfra::statemachine::ShutdownMode::DRAIN);
runtime.waitIdle();
```

`shutdown(DRAIN)` 停止接收新事件并保留已接受的事件。它本身不等待外部 executor 完成，应用应随后调用
`waitIdle()` 等待排空。`waitIdle()` 返回 `false` 表示队列中还有事件，但 executor 拒绝了重新提交的 drain
任务；`shutdown(DRAIN)` 遇到这种情况会丢弃这些事件并计入 dropped。没有 executor 时，`shutdown(DRAIN)` 同样只改变生命周期状态，调用方必须继续调用
`poll()` 处理队列。使用外部 executor 时，executor 的生命周期必须覆盖 `shutdown(DRAIN)` 和 `waitIdle()` 的整个过程。

没有线程池时可以不设 executor，改为调用 `poll()` 驱动队列。无参数的 `poll()` 一直处理到队列暂时为空，`poll(maxEvents)` 限制本次最多处理的事件数。多个线程可以安全地调用 `poll()`，Runtime 会串行驱动状态机。如果生产者持续投递事件，应使用有上限的 `poll(maxEvents)`，以免一次调用迟迟不返回。

`post()` 返回 `ACCEPTED`、`QUEUE_FULL`、`DROPPED`、`STOPPED`、`TIMEOUT` 或 `EXECUTOR_REJECTED`，只有 `ACCEPTED` 表示事件已被接受。队列满策略支持 `BLOCK`、`REJECT` 和 `DROP_NEWEST`。在状态机回调中再次 `post()` 只会排队，等当前事件处理完才执行。

Runtime 捕获事件处理期间 guard/action/entry/exit 回调抛出的异常，调用 `onError`，清空剩余事件并进入 `FAILED`，异常不会泄漏到线程池 worker。初始状态的 entry 在状态机构造时执行，构造阶段的异常由调用方处理。`onUnhandledEvent` 可用于记录未匹配的事件，`onProcessed` 可用于收集处理结果和指标。

## 高级状态图

Boost.SML 的层级状态、正交区域、历史状态、`process<>`、`defer<>`、`X` 终止状态和 `thread_safe<>` policy 都可以通过 `novainfra::statemachine` 使用。复杂状态图优先用层级状态和正交区域来组织，不要把多个互相依赖的流程塞进一个庞大的扁平枚举。

## 构建与测试

```bash
cmake --preset linux-ninja-debug
cmake --build --preset build-linux-ninja-debug -j2
ctest --test-dir build/linux-ninja-debug -R 'StateMachine' --output-on-failure
build/linux-ninja-debug/modules/state_machine/example_state_machine
```
