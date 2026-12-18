# NovaInfra

**English** | [简体中文](README.zh-CN.md)

NovaInfra is a modular C++17 infrastructure library for Linux applications. It covers
logging, configuration, thread pools, events, state machines, and SQLite access, and each
module can be adopted on its own.

Modules are small and have clear boundaries. Resources are managed with RAII, queues are
bounded, lifecycles are explicit, and components that need worker threads accept an injected
executor. Applications link only the modules they need, or combine several of them in one
process.

> The current release supports Linux only and requires C++17 and CMake 3.24 or later.
> NovaInfra is pre-1.0: every 0.x minor release may break the API and ABI. Review the
> module docs and commit history before upgrading.

The 0.3.0 feature scope is frozen. Read the [release notes](docs/releases/0.3.0.md) for
migration and validation results, and the [release checklist](docs/releases/0.3.0-checklist.md)
for the remaining publishing steps.

## Modules

| Module | CMake target | Key capabilities | Docs |
| --- | --- | --- | --- |
| Core | `NovaInfra::Core` | Common types, macros, assertions, platform utilities, queues, and header-only infrastructure | [Core docs](docs/core.md) |
| Logger | `NovaInfra::Logger` | Synchronous/asynchronous logging, console and file sinks, formatting, registry, backtrace | [Logger docs](docs/logger.md) |
| Config | `NovaInfra::Config` | Layered loading from TOML, environment variables, and command line; schema validation; immutable snapshots and file watching | [Config docs](docs/config.md) |
| ThreadPool | `NovaInfra::ThreadPool` | Fixed workers, bounded queue, blocking/non-blocking submission, `future`, and drain shutdown | [ThreadPool docs](docs/thread_pool.md) |
| SqlitePool | `NovaInfra::SqlitePool` | Exclusive write connection, read-only connection pool, prepared statements, transactions, WAL, and health checks | [SqlitePool docs](docs/sqlite_pool.md) |
| EventBus | `NovaInfra::EventBus` | Type-safe event publishing, RAII subscriptions, async queue, backpressure, and error statistics | [EventBus docs](docs/event_bus.md) |
| StateMachine | `NovaInfra::StateMachine` | Compile-time state charts based on Boost.SML and a bounded async runtime | [StateMachine docs](docs/state_machine.md) |

## Architecture

Every module depends on Core. EventBus and StateMachine run asynchronous work on an injected
executor, usually a ThreadPool:

```mermaid
graph TD
    App[Application]
    Core[Core]
    Logger[Logger]
    Config[Config]
    Pool[ThreadPool]
    DB[SqlitePool]
    Bus[EventBus]
    SM[StateMachine]

    Logger --> Core
    Config --> Core
    Pool --> Core
    DB --> Core
    Bus --> Core
    SM --> Core
    App --> Logger
    App --> Config
    App --> Pool
    App --> DB
    App --> Bus
    App --> SM
    Bus -.inject executor.-> Pool
    SM -.inject executor.-> Pool
```

`Logger` and `SqlitePool` manage their own background resources. `EventBus` and
`StateMachineRuntime` create no workers; the application passes them a `ThreadPool` or
another executor. `Config` loads configuration and publishes snapshots, and depends on no
module other than Core.

See the [overall architecture document](docs/architecture.md) for the complete layering,
data flow, and per-module design notes.

## Requirements

- Linux operating system.
- CMake 3.24 or later; Ninja is recommended.
- A compiler with C++17 support and pthreads.
- SQLite3 development libraries when `SqlitePool` is enabled (the default); the corresponding
  SQLCipher and crypto libraries when using SQLCipher.
- fmt >= 10 (Logger), toml++ >= 3 (Config, private) and, for test builds, GoogleTest.
  Installed packages are found with `find_package` first. Missing ones are downloaded at a
  pinned version (fmt 12.2.0, toml++ 3.4.0, GoogleTest 1.15.2) unless
  `NOVAINFRA_FETCH_DEPS=OFF`.

## Quick Start

Start with the [module combinations and 0.2 migration guide](docs/combinations.md).
To capture Linux load and memory in SQLite, follow the [NovaMonitor guide](docs/novamonitor.md).

### Build and Test

The repository provides Ninja presets: `linux-ninja-debug`, `linux-ninja-release`,
`linux-ninja-shared` (shared libraries), `linux-ninja-asan`, `linux-ninja-tsan`, and
`linux-ninja-offline` (no downloads; all dependencies must be installed). These presets require
Ninja and enable tests and `-Werror`.

```bash
cmake --preset linux-ninja-debug
cmake --build --preset build-linux-ninja-debug
ctest --preset test-linux-ninja-debug
```

A top-level build generates `compile_commands.json` by default, and every configure and build points
`build/compile_commands.json` at the build directory used last, so editors (clangd, VS Code
C/C++) can read one fixed path. Pass `-DCMAKE_EXPORT_COMPILE_COMMANDS=OFF` to turn this off.

Release build and install:

```bash
cmake --preset linux-ninja-release
cmake --build --preset build-linux-ninja-release
cmake --install build/linux-ninja-release --prefix "$PWD/build/prefix-release"
```

Presets install into `install/<preset>` by default; plain `cmake` builds use the standard
`CMAKE_INSTALL_PREFIX` (for example `/usr/local`).

The test suite includes `Package.*` tests that install the build into a private prefix and
build a consumer against it with `find_package`, so package breakage is caught by `ctest`.

On kernels with a high `vm.mmap_rnd_bits`, TSan binaries abort with "unexpected memory
mapping". Run the TSan tests with `setarch "$(uname -m)" -R ctest ...` or lower the sysctl.

### Use in an External Project

In a new directory, save the Logger example below as `main.cpp` and create this `CMakeLists.txt`.

```cmake
cmake_minimum_required(VERSION 3.24)
project(example LANGUAGES CXX)

find_package(NovaInfra 0.3 CONFIG REQUIRED COMPONENTS Logger ThreadPool)

add_executable(example main.cpp)
target_compile_features(example PRIVATE cxx_std_17)
target_link_libraries(example PRIVATE NovaInfra::Logger NovaInfra::ThreadPool)
```

Replace the path below with your Release install prefix and run these commands in the example directory.

```bash
cmake -S . -B build -G Ninja \
  -DCMAKE_PREFIX_PATH=/path/to/NovaInfra/build/prefix-release
cmake --build build
./build/example
```

`COMPONENTS` loads the requested modules and Core. A ThreadPool-only consumer needs neither
fmt nor SQLite. Omit the list to load every installed module. Missing required components
fail configuration. For optional ones, use `OPTIONAL_COMPONENTS` and check
`NovaInfra_<Component>_FOUND`. A request for 0.3 matches only 0.3.x.

A module's public headers and dependencies are propagated through the exported targets.
Logger links `fmt::fmt` publicly. Use the same fmt major version used to build Logger.
If the build used an external fmt, make sure the consumer can find it too. A downloaded
fmt is installed alongside NovaInfra.

NovaInfra can also be consumed from source with `add_subdirectory()` or `FetchContent`. As a
subproject it builds only the libraries: tests, examples and install rules default to OFF.

```cmake
set(NOVAINFRA_ENABLE_SQLITE_POOL OFF)
add_subdirectory(third_party/NovaInfra)
target_link_libraries(app PRIVATE NovaInfra::Logger)
```

All headers live under `<novainfra/...>`, for example `#include <novainfra/logger/log.h>`.

## Usage Examples

### Logger

```cpp
#include <novainfra/logger/log.h>

int main()
{
    auto logger = novainfra::log::factories::createConsoleLoggerMt("app");
    logger->setLevel(novainfra::log::Level::Info);
    logger->info("server started on port {}", 8080);
    logger->flush();
}
```

### ThreadPool

```cpp
#include <novainfra/thread_pool/thread_pool.h>

int main()
{
    novainfra::threadpool::ThreadPool pool({4, 1024, {}, {}});
    auto result = pool.submit([](int value) { return value * 2; }, 21);
    pool.post([] { /* fire-and-forget task */ });
    return result.get() == 42 ? 0 : 1;
}
```

### Config

Create `app.toml` in the working directory with one line, `server.port = 8080`.

```cpp
#include <novainfra/config/config.h>

#include <cstdint>
#include <string>
#include <utility>

int main(int argc, const char **argv)
{
    novainfra::config::Schema schema;
    schema.required<std::int64_t>("server.port", novainfra::config::FieldConstraints{1, 65535, {}, {}, {}});
    schema.optional<std::string>("server.host", "127.0.0.1");

    auto loaded = novainfra::config::ConfigManager::load(
        std::move(schema), {{"app.toml", true}}, "APP_", argc, argv);
    if (!loaded) {
        return 1;
    }

    auto port = loaded.value().snapshot().get<std::int64_t>("server.port");
    return port ? 0 : 1;
}
```

### EventBus

```cpp
#include <novainfra/event_bus/event_bus.h>

struct DeviceState { int value = 0; };

int main()
{
    novainfra::eventbus::EventBus bus;
    int received = 0;
    auto subscription = bus.subscribe<DeviceState>([&received](const DeviceState &state) {
        received = state.value;
    });
    bus.publish(DeviceState{42});
    return received == 42 ? 0 : 1;
}
```

More complete examples live in each module's `modules/<module>/examples` directory. For the
exact lifecycle, error, and concurrency semantics, refer to the module documentation.

## Build Options

### Module Switches

All modules are enabled by default and can be turned off as needed:

```bash
cmake -S . -B build/minimal -G Ninja \
  -DNOVAINFRA_ENABLE_SQLITE_POOL=OFF \
  -DNOVAINFRA_ENABLE_EVENT_BUS=OFF \
  -DNOVAINFRA_ENABLE_STATE_MACHINE=OFF
```

Every option is prefixed with `NOVAINFRA_`. The 0.1 names (`MODULES_*_ENABLE`,
`SQLITE_BACKEND`, `SQLCIPHER_CRYPTO`, `BUILD_BENCHMARKS`, `ENABLE_SANITIZERS`) are still
accepted with a deprecation warning.

Project options:

| Option | Default | Description |
| --- | --- | --- |
| `NOVAINFRA_ENABLE_<MODULE>` | `ON` | `LOGGER`, `CONFIG`, `THREAD_POOL`, `SQLITE_POOL`, `EVENT_BUS`, `STATE_MACHINE` |
| `NOVAINFRA_BUILD_TESTS` | top-level: `BUILD_TESTING`, else `OFF` | Build the test suite |
| `NOVAINFRA_BUILD_EXAMPLES` | top-level only | Default for every `NOVAINFRA_<MODULE>_BUILD_EXAMPLES` |
| `NOVAINFRA_BUILD_BENCHMARKS` | `OFF` | Default for every `NOVAINFRA_<MODULE>_BUILD_BENCHMARKS` |
| `NOVAINFRA_INSTALL` | top-level only | Generate install rules |
| `NOVAINFRA_FETCH_DEPS` | `ON` | Download missing dependencies; `OFF` requires installed packages |
| `NOVAINFRA_WARNINGS_AS_ERRORS` | `OFF` | Add `-Werror` to NovaInfra's own code (ON in presets/CI) |
| `NOVAINFRA_SANITIZER` | `NONE` | `ADDRESS` (ASan+UBSan) or `THREAD`; applies to NovaInfra's own build only |
| `NOVAINFRA_ENABLE_IPO` | `OFF` | Enable compiler-supported IPO in Release builds |
| `NOVAINFRA_SQLITE_BACKEND` | `plain` | `plain`, `sqlcipher`, or `auto` (warns when it falls back to plain) |
| `NOVAINFRA_SQLCIPHER_CRYPTO` | `openssl` | Crypto library for a bundled SQLCipher amalgamation |

ABI-affecting options. They change code in public headers, so they are recorded in the
generated `<novainfra/core/build_config.h>` and in the inline ABI namespace (for example
`novainfra::v0_3_notid`). Code built against a differently configured NovaInfra fails to link
instead of misbehaving:

| Option | Default | Description |
| --- | --- | --- |
| `NOVAINFRA_NO_EXCEPTIONS` | `OFF` | Build NovaInfra with `-fno-exceptions`; error-handling semantics change |
| `NOVAINFRA_NO_THREAD_ID` | `OFF` | Do not record thread ids in log messages |
| `NOVAINFRA_NO_TLS` | `OFF` | Do not use thread-local caches |
| `NOVAINFRA_CLOCK_COARSE` | `OFF` | Use `CLOCK_REALTIME_COARSE` for log timestamps |
| `NOVAINFRA_NO_TZ_OFFSET` | `OFF` | Omit the `%z` timezone offset |
| `NOVAINFRA_PREVENT_CHILD_FD` | `ON` | Open log files with `O_CLOEXEC` so `fork()`+`exec()` children do not inherit them |

Shared builds (`BUILD_SHARED_LIBS=ON`) export only the public API (hidden visibility by
default) and use versioned SONAMEs such as `libnovainfra_logger.so.0.3`.

### Benchmarks

Logger, Config, ThreadPool, SqlitePool, and EventBus provide optional microbenchmarks. Using
a Release configuration as an example:

```bash
cmake -S . -B build/performance -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DNOVAINFRA_BUILD_BENCHMARKS=ON
cmake --build build/performance
```

The results are a throughput baseline for the machine they run on, not a prediction for real
workloads. Benchmarks report per-operation or per-task P50/P95/P99 latency and the peak RSS of
the process. Values labeled `batch-mean p95` are percentiles of per-batch averages, not of
individual operations.

Sanitizers use a separate build directory (`linux-ninja-asan` / `linux-ninja-tsan`). Their
flags apply to NovaInfra's own targets and are not exported to consumers.

## Directory Structure

```text
NovaInfra/
├── modules/
│   ├── core/
│   ├── logger/
│   ├── config/
│   ├── thread_pool/
│   ├── sqlite_pool/
│   ├── event_bus/
│   └── state_machine/
├── examples/
│   ├── combinations/
│   └── novamonitor/
├── docs/
├── cmake/
├── tests/            # package / install integration tests
├── .github/workflows/
├── CMakeLists.txt
├── CMakePresets.json
└── README.md
```

Each module directory contains its own public headers, implementation, examples, and tests;
`docs/` holds usage guides and module architecture notes.

## Third Party and License

The project includes or fetches the following third-party components:

- fmt (>= 10; 12.2.0 when downloaded), linked by Logger as `fmt::fmt`.
- toml++ 3.4.0, Config's private TOML parsing dependency.
- GoogleTest 1.15.2, used when test builds are enabled.
- Boost.SML, a single-header library vendored with the source in StateMachine.
- Parts of the Core/Logger code derive from spdlog's MIT-licensed code.

For copyright, license texts, and provenance mapping, see
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) and [LICENSE](LICENSE).
