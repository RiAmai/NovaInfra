# NovaInfra 总体架构

[English](architecture.md) | **简体中文**

NovaInfra 是一组面向 Linux 应用的 C++17 基础设施模块。模块通过 CMake 独立构建、安装和测试，公共依赖通过 `NovaInfra::...` 目标表达。应用可以只选用需要的模块，也可以在一个进程里组合多个模块。

## 设计原则

- 模块职责单一，模块之间通过公共 API 和依赖注入协作。
- 资源使用 RAII 管理，连接、订阅、任务和状态机运行时都有明确生命周期。
- 并发组件使用有界队列、显式阻塞策略和可观测状态，避免无限制地积压工作。
- 线程归属清晰：需要线程的组件自己管理线程，不需要线程的组件使用调用方提供的 executor。
- `Core` 提供公共基础设施，业务应用决定事件、状态和持久化如何组合。

## 模块分层

### 基础层

`Core` 是 header-only 基础层，提供类型别名、宏、命名空间、断言、队列和平台辅助工具。其他模块都依赖 `NovaInfra::Core`，Core 不依赖任何上层模块。

### 基础设施层

- **Logger**：同步和异步日志、格式化、日志级别、文件/控制台 sink、注册表和 backtrace。异步模式管理自己的日志处理线程。
- **ThreadPool**：固定数量 worker、有界任务队列、阻塞和非阻塞提交、`future` 结果以及 drain 式关闭。
- **SqlitePool**：一个独占写连接和多个只读连接，提供预编译语句、事务、WAL 维护、连接健康检查以及可选 SQLCipher 接入。

### 集成层

- **EventBus**：进程内类型安全事件总线。同步发布在调用线程执行，异步发布把任务提交到外部 executor；EventBus 本身不创建 worker。
- **StateMachine**：基于 vendored Boost.SML 的编译期状态图，支持 guard、action、层级状态和正交状态。`StateMachineRuntime` 提供有界 FIFO 事件队列，但线程由外部 executor 提供。

### Config

`Config` 提供 TOML 文件、环境变量和命令行来源的分层加载。Schema 负责默认值、必填字段、
类型约束和校验；成功加载后发布不可变快照，读取线程不需要持有配置锁。可选文件轮询监听器
会在解析和校验成功后原子替换快照，失败时保留旧快照并报告诊断。Config 不依赖 Logger、
ThreadPool 或 EventBus。

## 模块文档

- [Core 基础模块架构](core.zh-CN.md)
- [Logger 使用与架构](logger.zh-CN.md)
- [Config 使用与架构](config.zh-CN.md)
- [ThreadPool 使用与架构](thread_pool.zh-CN.md)
- [SqlitePool 使用与架构](sqlite_pool.zh-CN.md)
- [EventBus 使用与架构](event_bus.zh-CN.md)
- [StateMachine 使用与架构](state_machine.zh-CN.md)

## 依赖关系

```mermaid
graph TD
    App[应用程序]
    Core[Core 基础设施]
    Logger[Logger]
    Pool[ThreadPool]
    Bus[EventBus]
    SM[StateMachine]
    DB[SqlitePool]
    Config[Config]

    Logger --> Core
    Config --> Core
    Pool --> Core
    Bus --> Core
    SM --> Core
    DB --> Core
    App --> Logger
    App --> Pool
    App --> Bus
    App --> SM
    App --> DB
    App -.可选.-> Config
    Bus -.注入 executor.-> Pool
    SM -.注入 executor.-> Pool
```

模块之间没有隐式的全局调度依赖。EventBus 和 StateMachineRuntime 可以接入 `NovaInfra::ThreadPool`，也可以接入应用已有的 executor；SqlitePool 的数据库连接和 Logger 的日志线程分别由各自模块管理。

## 典型运行时数据流

```mermaid
flowchart LR
    Input[外部输入]
    Bus[EventBus]
    Pool[ThreadPool]
    Machine[StateMachine]
    DB[SqlitePool]
    Log[Logger]

    Input --> Bus
    Bus --> Pool
    Pool --> Machine
    Machine --> DB
    Input --> Log
    Bus --> Log
    Machine --> Log
    DB --> Log
```

典型用法是：应用把输入转换为 typed event 交给 EventBus 发布，异步工作在 ThreadPool 上执行，StateMachine 处理状态变化，需要持久化的数据写入 SqlitePool，各阶段都通过 Logger 记录日志。这只是一种推荐组合，模块也可以单独使用。

[NovaMonitor](novamonitor.zh-CN.md) 在应用层组合这些模块。主线程采样并驱动同步状态机，EventBus 通过注入的 ThreadPool 串行投递同一类型的采样事件。订阅者负责写入 SQLite。配置变更由主线程应用，模块之间无需添加依赖。

## 构建、安装和测试

顶层 CMake 通过以下开关控制模块：

- `NOVAINFRA_ENABLE_LOGGER`
- `NOVAINFRA_ENABLE_EVENT_BUS`
- `NOVAINFRA_ENABLE_CONFIG`
- `NOVAINFRA_ENABLE_THREAD_POOL`
- `NOVAINFRA_ENABLE_SQLITE_POOL`
- `NOVAINFRA_ENABLE_STATE_MACHINE`

每个模块导出一个 CMake target，例如 `NovaInfra::Logger`、`NovaInfra::ThreadPool`、`NovaInfra::EventBus`、`NovaInfra::StateMachine` 和 `NovaInfra::SqlitePool`。NovaInfra 作为顶层项目时默认构建示例和测试；作为子项目（`add_subdirectory` / `FetchContent`）时只构建库。benchmark 默认关闭，可用 `NOVAINFRA_BUILD_BENCHMARKS` 统一开启或按模块单独开启。

安装后，应用通过 `find_package(NovaInfra)` 获取导出的目标，可以用 `COMPONENTS` 只请求需要的模块：

```cmake
find_package(NovaInfra 0.3 CONFIG REQUIRED COMPONENTS ThreadPool SqlitePool)
target_link_libraries(my_app PRIVATE NovaInfra::ThreadPool NovaInfra::SqlitePool)
```

### 版本与 ABI

- 版本遵循 SemVer。1.0 之前，每个 0.x 次版本都可能破坏 API/ABI：`find_package(NovaInfra 0.3)` 只接受 0.3.x，动态库 SONAME 为 `libnovainfra_<module>.so.0.3`。
- 所有符号位于内联 ABI 命名空间中（例如 `novainfra::v0_3`）。会改变公共头文件代码的构建选项（`NOVAINFRA_NO_EXCEPTIONS`、`NOVAINFRA_NO_TLS`、`NOVAINFRA_NO_THREAD_ID` 等）记录在生成的 `<novainfra/core/build_config.h>` 中，并追加到 ABI 标签（例如 `novainfra::v0_3_notid`；`NOVAINFRA_PREVENT_CHILD_FD` 默认开启，关闭时追加 `_inheritfd`）。混用不同配置会在链接阶段报错。代码仍然写 `novainfra::log::Logger`。
- 动态库默认隐藏符号，只导出标注了 `NOVAINFRA_<MODULE>_API` 的公共 API；fmt、toml++ 等依赖的符号不会导出。
- Sanitizer、`-Werror` 等标志只作用于 NovaInfra 自身的构建，不会通过导出的 target 传给使用方。

模块的源码、公共头文件、示例和测试放在各自的 `modules/<name>` 目录中，避免跨模块共享实现细节。
