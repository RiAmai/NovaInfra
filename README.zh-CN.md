# NovaInfra

[English](README.md) | **简体中文**

NovaInfra 是面向 Linux 应用的模块化 C++17 基础设施库，包含日志、配置、线程池、事件、状态机和
SQLite 访问等模块，每个模块都可以单独接入。

模块小、边界清楚。资源用 RAII 管理，队列有上限，生命周期显式可控，需要工作线程的组件由调用方
注入执行器。应用只链接用到的模块，也可以在一个进程里组合使用多个模块。

> 当前版本仅支持 Linux，要求 C++17 和 CMake 3.24 或更高版本。
> NovaInfra 尚未到 1.0：每个 0.x 次版本都可能破坏 API 和 ABI，升级前请先查阅
> 各模块文档与提交记录。

0.3.0 功能范围已冻结。[发布说明](docs/releases/0.3.0.zh-CN.md)记录升级方式和验证结果，
[发布检查清单](docs/releases/0.3.0-checklist.zh-CN.md)列出验收状态和待办发布步骤。

## 模块

| 模块 | CMake target | 主要能力 | 文档 |
| --- | --- | --- | --- |
| Core | `NovaInfra::Core` | 公共类型、宏、断言、平台工具、队列和 header-only 基础设施 | [Core 文档](docs/core.zh-CN.md) |
| Logger | `NovaInfra::Logger` | 同步/异步日志、控制台和文件 Sink、格式化、Registry、Backtrace | [Logger 文档](docs/logger.zh-CN.md) |
| Config | `NovaInfra::Config` | TOML、环境变量和命令行分层加载，Schema 校验，不可变快照和文件监听 | [Config 文档](docs/config.zh-CN.md) |
| ThreadPool | `NovaInfra::ThreadPool` | 固定 worker、有界队列、阻塞/非阻塞提交、`future` 和 drain shutdown | [ThreadPool 文档](docs/thread_pool.zh-CN.md) |
| SqlitePool | `NovaInfra::SqlitePool` | 独占写连接、只读连接池、预编译语句、事务、WAL 和健康检查 | [SqlitePool 文档](docs/sqlite_pool.zh-CN.md) |
| EventBus | `NovaInfra::EventBus` | 类型安全事件发布、RAII 订阅、异步队列、背压和错误统计 | [EventBus 文档](docs/event_bus.zh-CN.md) |
| StateMachine | `NovaInfra::StateMachine` | 基于 Boost.SML 的编译期状态图和有界异步 Runtime | [StateMachine 文档](docs/state_machine.zh-CN.md) |

## 架构

所有模块都依赖 Core。EventBus 和 StateMachine 的异步工作运行在注入的执行器上，通常是 ThreadPool：

```mermaid
graph TD
    App[应用程序]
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
    Bus -.注入 executor.-> Pool
    SM -.注入 executor.-> Pool
```

`Logger` 和 `SqlitePool` 自己管理后台资源；`EventBus` 和 `StateMachineRuntime` 不创建 worker，
由应用传入 `ThreadPool` 或其他执行器。`Config` 负责读取配置和发布快照，除 Core 外不依赖其他模块。

完整的分层、数据流和各模块设计说明见 [总体架构文档](docs/architecture.zh-CN.md)。

## 环境要求

- Linux 操作系统。
- CMake 3.24 或更高版本，推荐使用 Ninja。
- 支持 C++17 的编译器和 pthreads。
- 默认启用 `SqlitePool` 时，需要 SQLite3 开发库；使用 SQLCipher 时需要对应的 SQLCipher 和加密库。
- fmt >= 10（Logger）、toml++ >= 3（Config 私有依赖），测试构建还需要 GoogleTest。
  优先通过 `find_package` 查找已安装的包；找不到时下载固定版本（fmt 12.2.0、toml++ 3.4.0、
  GoogleTest 1.15.2）。设置 `NOVAINFRA_FETCH_DEPS=OFF` 可禁止下载。

## 快速开始

想先看看模块怎么配合？从[组合示例和 0.2 升级指南](docs/combinations.zh-CN.md)入手。
要在 Linux 主机上采集负载和内存，按 [NovaMonitor 部署指南](docs/novamonitor.zh-CN.md)写入第一条 SQLite 记录。

### 构建和测试

仓库提供以下 Ninja preset：`linux-ninja-debug`、`linux-ninja-release`、`linux-ninja-shared`（动态库）、
`linux-ninja-asan`、`linux-ninja-tsan`，以及 `linux-ninja-offline`（不下载，所有依赖须已安装）。
这些预设需要 Ninja，默认开启测试和 `-Werror`。

```bash
cmake --preset linux-ninja-debug
cmake --build --preset build-linux-ninja-debug
ctest --preset test-linux-ninja-debug
```

作为顶层项目构建时默认生成 `compile_commands.json`，每次 configure 和 build 都会把
`build/compile_commands.json` 指向最近一次使用的构建目录，编辑器（clangd、VS Code C/C++）只需读取这一个固定路径。
传入 `-DCMAKE_EXPORT_COMPILE_COMMANDS=OFF` 可关闭。

Release 构建和安装：

```bash
cmake --preset linux-ninja-release
cmake --build --preset build-linux-ninja-release
cmake --install build/linux-ninja-release --prefix "$PWD/build/prefix-release"
```

使用 preset 时默认安装到 `install/<preset>`；直接用 `cmake` 构建时使用标准的 `CMAKE_INSTALL_PREFIX`
（例如 `/usr/local`）。

测试集包含 `Package.*` 测试：它们把构建结果安装到私有前缀，再用 `find_package` 构建一个使用方，
打包问题会直接在 `ctest` 中暴露。

在 `vm.mmap_rnd_bits` 较高的新内核上，TSan 程序会报 "unexpected memory mapping" 并退出。
可以用 `setarch "$(uname -m)" -R ctest ...` 运行 TSan 测试，或调低该 sysctl。

### 在外部项目中使用

在新目录中把下文的 Logger 示例保存为 `main.cpp`，再创建以下 `CMakeLists.txt`。

```cmake
cmake_minimum_required(VERSION 3.24)
project(example LANGUAGES CXX)

find_package(NovaInfra 0.3 CONFIG REQUIRED COMPONENTS Logger ThreadPool)

add_executable(example main.cpp)
target_compile_features(example PRIVATE cxx_std_17)
target_link_libraries(example PRIVATE NovaInfra::Logger NovaInfra::ThreadPool)
```

将下方路径替换为实际的 Release 安装前缀，在示例目录中构建并运行。

```bash
cmake -S . -B build -G Ninja \
  -DCMAKE_PREFIX_PATH=/path/to/NovaInfra/build/prefix-release
cmake --build build
./build/example
```

`COMPONENTS` 只加载指定模块和 Core。例如，只请求 ThreadPool 时，无需在应用构建环境中安装 fmt 或 SQLite。
省略组件列表会加载安装包中的全部模块。缺少必需组件时配置失败。可选组件可用 `OPTIONAL_COMPONENTS` 声明，
再检查 `NovaInfra_<组件名>_FOUND`。指定 0.3 时只匹配 0.3.x。

导出的目标会传递所需的头文件路径和依赖。Logger 公开链接 `fmt::fmt`，使用方需要匹配构建 Logger 时的 fmt 主版本。
若构建时使用了外部 fmt，请确保使用方也能找到它。NovaInfra 下载的 fmt 会随库一起安装。

也可以通过 `add_subdirectory()` 或 `FetchContent` 从源码使用 NovaInfra。作为子项目时只构建库本身，
测试、示例和安装规则默认关闭。

```cmake
set(NOVAINFRA_ENABLE_SQLITE_POOL OFF)
add_subdirectory(third_party/NovaInfra)
target_link_libraries(app PRIVATE NovaInfra::Logger)
```

所有头文件都位于 `<novainfra/...>` 下，例如 `#include <novainfra/logger/log.h>`。

## 使用示例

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

在程序的工作目录中创建 `app.toml`，写入一行 `server.port = 8080`。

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

更多完整示例位于各模块的 `modules/<module>/examples` 目录，具体生命周期、错误和并发语义以模块文档为准。

## 构建选项

### 模块开关

所有模块默认启用，可以按需关闭：

```bash
cmake -S . -B build/minimal -G Ninja \
  -DNOVAINFRA_ENABLE_SQLITE_POOL=OFF \
  -DNOVAINFRA_ENABLE_EVENT_BUS=OFF \
  -DNOVAINFRA_ENABLE_STATE_MACHINE=OFF
```

所有选项都带 `NOVAINFRA_` 前缀。0.1 的旧名称（`MODULES_*_ENABLE`、`SQLITE_BACKEND`、
`SQLCIPHER_CRYPTO`、`BUILD_BENCHMARKS`、`ENABLE_SANITIZERS`）仍然可用，但会输出弃用警告。

项目选项：

| 选项 | 默认值 | 说明 |
| --- | --- | --- |
| `NOVAINFRA_ENABLE_<MODULE>` | `ON` | `LOGGER`、`CONFIG`、`THREAD_POOL`、`SQLITE_POOL`、`EVENT_BUS`、`STATE_MACHINE` |
| `NOVAINFRA_BUILD_TESTS` | 顶层项目取 `BUILD_TESTING`，否则 `OFF` | 构建测试 |
| `NOVAINFRA_BUILD_EXAMPLES` | 仅顶层项目开启 | 各 `NOVAINFRA_<MODULE>_BUILD_EXAMPLES` 的默认值 |
| `NOVAINFRA_BUILD_BENCHMARKS` | `OFF` | 各 `NOVAINFRA_<MODULE>_BUILD_BENCHMARKS` 的默认值 |
| `NOVAINFRA_INSTALL` | 仅顶层项目开启 | 生成安装规则 |
| `NOVAINFRA_FETCH_DEPS` | `ON` | 下载缺失的依赖；`OFF` 时要求依赖已安装 |
| `NOVAINFRA_WARNINGS_AS_ERRORS` | `OFF` | 对 NovaInfra 自身代码加 `-Werror`（preset 和 CI 中开启） |
| `NOVAINFRA_SANITIZER` | `NONE` | `ADDRESS`（ASan+UBSan）或 `THREAD`；只作用于 NovaInfra 自身的构建 |
| `NOVAINFRA_ENABLE_IPO` | `OFF` | 在 Release 构建中启用编译器支持的 IPO |
| `NOVAINFRA_SQLITE_BACKEND` | `plain` | `plain`、`sqlcipher` 或 `auto`（回退到 plain 时给出警告） |
| `NOVAINFRA_SQLCIPHER_CRYPTO` | `openssl` | 编译内置 SQLCipher amalgamation 时使用的加密库 |

影响 ABI 的选项。它们会改变公共头文件中的代码，因此记录在生成的 `<novainfra/core/build_config.h>`
和内联 ABI 命名空间中（例如 `novainfra::v0_3_notid`）。针对不同配置的 NovaInfra 编译出的代码会在
链接时报错，而不是在运行时出问题：

| 选项 | 默认值 | 说明 |
| --- | --- | --- |
| `NOVAINFRA_NO_EXCEPTIONS` | `OFF` | 使用 `-fno-exceptions` 构建 NovaInfra；错误处理语义会改变 |
| `NOVAINFRA_NO_THREAD_ID` | `OFF` | 日志消息中不记录线程 id |
| `NOVAINFRA_NO_TLS` | `OFF` | 不使用线程局部缓存 |
| `NOVAINFRA_CLOCK_COARSE` | `OFF` | 日志时间戳使用 `CLOCK_REALTIME_COARSE` |
| `NOVAINFRA_NO_TZ_OFFSET` | `OFF` | 省略 `%z` 时区偏移 |
| `NOVAINFRA_PREVENT_CHILD_FD` | `ON` | 以 `O_CLOEXEC` 打开日志文件，`fork()`+`exec()` 的子进程不会继承 |

动态库构建（`BUILD_SHARED_LIBS=ON`）默认隐藏符号，只导出公共 API，并使用带版本号的 SONAME，
例如 `libnovainfra_logger.so.0.3`。

### Benchmark

Logger、Config、ThreadPool、SqlitePool 和 EventBus 提供可选 microbenchmark。以 Release 配置为例：

```bash
cmake -S . -B build/performance -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DNOVAINFRA_BUILD_BENCHMARKS=ON
cmake --build build/performance
```

Benchmark 结果只是当前机器上的吞吐基线，不能用来预估实际业务的性能。输出包括逐操作或逐任务的
P50/P95/P99 延迟和进程峰值 RSS；标为 `batch-mean p95` 的值是按批次平均后再取的分位数，不是单次操作的分位数。

Sanitizer 使用独立的构建目录（`linux-ninja-asan` / `linux-ninja-tsan`）。相关编译选项只作用于
NovaInfra 自身的 target，不会导出给使用方。

## 目录结构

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
├── tests/            # 打包与安装集成测试
├── .github/workflows/
├── CMakeLists.txt
├── CMakePresets.json
└── README.md
```

每个模块目录包含自己的公共头文件、实现、示例和测试；`docs/` 保存使用说明和模块架构说明。

## 第三方与许可证

项目包含或获取以下第三方组件：

- fmt（>= 10；自动下载时为 12.2.0），Logger 以 `fmt::fmt` 方式链接。
- toml++ 3.4.0，Config 的私有 TOML 解析依赖。
- GoogleTest 1.15.2，启用测试构建时使用。
- Boost.SML，StateMachine 中随源码 vendored 的单头文件库。
- 部分 Core/Logger 代码来源于 spdlog 的 MIT 许可代码。

版权、许可证文本和来源映射见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) 和 [LICENSE](LICENSE)。
