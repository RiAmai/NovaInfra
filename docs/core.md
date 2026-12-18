# NovaInfra Core Module

**English** | [简体中文](core.zh-CN.md)

`NovaInfra::Core` is NovaInfra's header-only foundation layer. It gives every module the same
types, compile-time macros, platform helpers, assertions and basic queues. It creates no threads,
owns no process-wide services, and does not depend on Logger, ThreadPool or any other higher-level
module.

## Module architecture

```mermaid
flowchart TB
    Core[NovaInfra::Core]
    Types[Common types and namespaces]
    Macros[Compile-time macros and exception adapters]
    Queues[Queues]
    Platform[Linux platform utilities]
    Assert[Assertions and fatal errors]

    Core --> Types
    Core --> Macros
    Core --> Queues
    Core --> Platform
    Core --> Assert
    Logger[Logger] --> Core
    Pool[ThreadPool] --> Core
    Bus[EventBus] --> Core
    DB[SqlitePool] --> Core
    SM[StateMachine] --> Core
    Config[Config] --> Core
```

### Components

- `novainfra/core/namespace.h`, `novainfra/core/types.h` and `novainfra/core/version.h` provide the namespaces, integer aliases, byte buffers, time points, task types and version information.
- `novainfra/core/macros.h` defines `NOVAINFRA_NOEXCEPT`, exception-catching helpers, non-copyable/non-movable declarations and compiler feature checks, so all modules follow the same `NOVAINFRA_NO_EXCEPTIONS` build convention.
- `novainfra/core/mpmc_blocking_queue.h` is a multi-producer, multi-consumer queue with blocking, non-blocking and bounded enqueue, and counters for dropped and overwritten items.
- `novainfra/core/circular_queue.h` is a fixed-capacity ring buffer that overwrites the oldest element when full. It keeps recent data, for example the log backtrace.
- `novainfra/core/os_utils.h` has helpers for files, directories, terminals, thread IDs, time and platform I/O.
- `novainfra/core/assert.h` and `novainfra/core/singleton.h` handle assertion failures and provide a lightweight in-process singleton helper.

### Concurrency, lifecycle and failure handling

Core's queues protect their state with a mutex, condition variables and atomic counters, but they
own no workers. The caller decides which thread consumes a queue, when producers stop, and what
happens to elements left at shutdown. `CircularQueue` is not thread-safe; callers must serialize
access to it.

Core's helpers and type aliases do not manage application resources. Higher-level modules manage
connections, tasks, subscriptions and threads with RAII objects, so Core adds no lifecycle
dependencies between modules.

### Dependency boundary

Core depends only on the C++17 standard library and Linux platform interfaces. Higher-level modules
can link `NovaInfra::Core` directly. Core never depends on a higher-level target and provides no
global executor, logger or configuration service.

## Build and usage

`NovaInfra::Core` is an interface library. Installing it copies the headers and exports a CMake
target:

```cmake
find_package(NovaInfra 0.3 CONFIG REQUIRED COMPONENTS Core)
target_link_libraries(my_app PRIVATE NovaInfra::Core)
```

Applications rarely need to link Core on its own: linking any other NovaInfra module brings in
Core's include path and dependencies as well.
