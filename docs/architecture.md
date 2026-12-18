# NovaInfra Architecture

**English** | [简体中文](architecture.zh-CN.md)

NovaInfra is a set of C++17 infrastructure modules for Linux applications. Each module is built, installed and tested on its own through CMake, and public dependencies are expressed as `NovaInfra::...` targets. Applications can use only the modules they need, or combine several of them in one process.

## Design principles

- Each module has a single responsibility. Modules work together through public APIs and dependency injection.
- Resources are managed with RAII. Connections, subscriptions, tasks and state machine runtimes all have explicit lifecycles.
- Concurrent components use bounded queues, explicit blocking policies and observable state, so work cannot pile up without limit.
- Thread ownership is clear: a component that needs threads manages them itself, and a component that does not uses an executor supplied by the caller.
- `Core` provides the shared foundation; the application decides how events, state and persistence fit together.

## Module layers

### Foundation

`Core` is the header-only foundation layer: type aliases, macros, namespaces, assertions, queues and platform helpers. Every other module depends on `NovaInfra::Core`, and Core depends on no higher-level module.

### Infrastructure

- **Logger**: synchronous and asynchronous logging, formatting, log levels, file and console sinks, a registry, and backtrace. Asynchronous mode manages its own logging thread.
- **ThreadPool**: a fixed number of workers, a bounded task queue, blocking and non-blocking submission, `future` results, and drain-style shutdown.
- **SqlitePool**: one exclusive write connection and several read-only connections, with prepared statements, transactions, WAL maintenance, connection health checks and optional SQLCipher support.

### Integration

- **EventBus**: an in-process, type-safe event bus. Synchronous publishing runs on the calling thread; asynchronous publishing submits tasks to an external executor. EventBus creates no workers itself.
- **StateMachine**: compile-time state charts based on the vendored Boost.SML, with guards, actions, hierarchical states and orthogonal regions. `StateMachineRuntime` provides a bounded FIFO event queue, while threads come from an external executor.

### Config

`Config` loads layered configuration from TOML files, environment variables and the command
line. The schema defines defaults, required fields, type constraints and validation. A successful
load publishes an immutable snapshot, so reader threads need no configuration lock. The optional
polling file watcher replaces the snapshot atomically after parsing and validation succeed; on
failure it keeps the old snapshot and reports diagnostics. Config does not depend on Logger,
ThreadPool or EventBus.

## Module documentation

- [Core module architecture](core.md)
- [Logger usage and architecture](logger.md)
- [Config usage and architecture](config.md)
- [ThreadPool usage and architecture](thread_pool.md)
- [SqlitePool usage and architecture](sqlite_pool.md)
- [EventBus usage and architecture](event_bus.md)
- [StateMachine usage and architecture](state_machine.md)

## Dependencies

```mermaid
graph TD
    App[Application]
    Core[Core]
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
    App -.optional.-> Config
    Bus -.inject executor.-> Pool
    SM -.inject executor.-> Pool
```

Modules share no hidden global scheduler. EventBus and StateMachineRuntime can run on `NovaInfra::ThreadPool` or on an executor the application already has. SqlitePool manages its own database connections and Logger its own logging thread.

## Typical runtime data flow

```mermaid
flowchart LR
    Input[External input]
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

A typical application turns input into typed events and publishes them on the EventBus. Asynchronous work runs on the ThreadPool, the StateMachine handles state changes, data that must persist goes to SqlitePool, and every stage logs through Logger. This is only a suggested combination; each module also works on its own.

[NovaMonitor](novamonitor.md) combines these modules in the application. The main thread samples metrics, applies configuration changes and drives the synchronous state machine. EventBus dispatches measurements in order on an injected ThreadPool. A subscriber writes them to SQLite. This keeps service policy out of the libraries.

## Build, install and test

The top-level CMake project enables modules with these options:

- `NOVAINFRA_ENABLE_LOGGER`
- `NOVAINFRA_ENABLE_EVENT_BUS`
- `NOVAINFRA_ENABLE_CONFIG`
- `NOVAINFRA_ENABLE_THREAD_POOL`
- `NOVAINFRA_ENABLE_SQLITE_POOL`
- `NOVAINFRA_ENABLE_STATE_MACHINE`

Each module exports one CMake target, for example `NovaInfra::Logger`, `NovaInfra::ThreadPool`, `NovaInfra::EventBus`, `NovaInfra::StateMachine` and `NovaInfra::SqlitePool`. As the top-level project, NovaInfra builds examples and tests by default; as a subproject (`add_subdirectory` / `FetchContent`) it builds only the libraries. Benchmarks are off by default and can be enabled all at once with `NOVAINFRA_BUILD_BENCHMARKS` or per module.

After installation, applications get the exported targets through `find_package(NovaInfra)` and can request only the modules they need with `COMPONENTS`:

```cmake
find_package(NovaInfra 0.3 CONFIG REQUIRED COMPONENTS ThreadPool SqlitePool)
target_link_libraries(my_app PRIVATE NovaInfra::ThreadPool NovaInfra::SqlitePool)
```

### Versioning and ABI

- Versions follow SemVer. Before 1.0, every 0.x minor release may break the API/ABI: `find_package(NovaInfra 0.3)` accepts only 0.3.x, and the shared library SONAME is `libnovainfra_<module>.so.0.3`.
- All symbols live in an inline ABI namespace (for example `novainfra::v0_3`). Build options that change public header code (`NOVAINFRA_NO_EXCEPTIONS`, `NOVAINFRA_NO_TLS`, `NOVAINFRA_NO_THREAD_ID` and others) are recorded in the generated `<novainfra/core/build_config.h>` and appended to the ABI tag (for example `novainfra::v0_3_notid`; `NOVAINFRA_PREVENT_CHILD_FD` is on by default, and turning it off appends `_inheritfd`). Mixing differently configured builds fails at link time. Source code still writes `novainfra::log::Logger`.
- Shared libraries hide symbols by default and export only the public API marked with `NOVAINFRA_<MODULE>_API`; symbols from dependencies such as fmt and toml++ are not exported.
- Flags such as sanitizers and `-Werror` apply only to NovaInfra's own build and are not passed to consumers through the exported targets.

Each module keeps its sources, public headers, examples and tests in its own `modules/<name>` directory, so modules do not share implementation details.
