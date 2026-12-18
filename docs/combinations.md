# Combining modules and upgrading from 0.2

English | [简体中文](combinations.zh-CN.md)

## Run the four examples

Run these commands at the repository root with the default modules and exceptions enabled. Each example links its own pair of modules and cleans up any temporary files.

```bash
cmake --preset linux-ninja-debug
cmake --build --preset build-linux-ninja-debug
ctest --test-dir build/linux-ninja-debug -R '^Combination\.' --output-on-failure
```

| Example | What to check |
| --- | --- |
| [Config + Logger](../examples/combinations/config_logger.cpp) | Change the log level, then verify that a failed reload preserves the last valid snapshot. |
| [ThreadPool + EventBus](../examples/combinations/pool_bus.cpp) | Submit work with `tryPost`, allow queue rejection and compare accepted and delivered counts after shutdown. |
| [ThreadPool + StateMachine](../examples/combinations/pool_state.cpp) | Inject a pool into the runtime, drain events and check the final state. |
| [ThreadPool + SqlitePool](../examples/combinations/pool_sqlite.cpp) | Bound writer acquisition, commit on a worker, propagate errors through `future::get` and check the saved value. |

CMake skips pairs with missing modules. To check the installed package, build the examples separately.

```bash
cmake --install build/linux-ninja-debug --prefix "$PWD/build/prefix-debug"
cmake -S examples/combinations -B build/combinations -G Ninja -DCMAKE_PREFIX_PATH="$PWD/build/prefix-debug"
cmake --build build/combinations
ctest --test-dir build/combinations --output-on-failure
```

## Add modules to an application

For an existing target called `app`, request the modules you use. Core and the thread dependency come with them.

```cmake
find_package(NovaInfra 0.3 CONFIG REQUIRED COMPONENTS ThreadPool EventBus)
target_link_libraries(app PRIVATE NovaInfra::ThreadPool NovaInfra::EventBus)
```

Create the pool before the bus. Keep the subscription and all data accessed by callbacks alive until the bus drains. Shut down the pool last. [NovaMonitor](novamonitor.md) shows how to coordinate configuration watching, sampling, database writes and shutdown.

## Upgrade from 0.2 to 0.3

1. Install 0.3 into a fresh prefix and use a new consumer build directory. Update `CMAKE_PREFIX_PATH` and check the cached `NovaInfra_DIR`.
2. Change `find_package(NovaInfra 0.2 ...)` to request 0.3 as above. The 0.x package uses `SameMinorVersion`, so a request for 0.2 excludes 0.3.
3. Replace any direct inclusion of `NovaInfraTargets.cmake` with `find_package`. Exports are split by component. List all modules used directly, or omit the list to load all installed modules. Only Logger needs a matching fmt major version and only SqlitePool needs the database backend.
4. The public module APIs and target names are unchanged. The default ABI namespace changes from `v0_2` to `v0_3` and the shared library suffix from `.so.0.2` to `.so.0.3`. Rebuild the application and all dependent libraries with matching ABI options and deploy them together.
