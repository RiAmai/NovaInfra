# 模块组合与 0.2 升级指南

[English](combinations.md) | 简体中文

## 跑通四个示例

在仓库根目录执行下列命令。默认开启所有模块和异常支持。示例只链接各自需要的两个模块，运行结束会清理临时文件。

```bash
cmake --preset linux-ninja-debug
cmake --build --preset build-linux-ninja-debug
ctest --test-dir build/linux-ninja-debug -R '^Combination\.' --output-on-failure
```

| 示例 | 可以验证的行为 |
| --- | --- |
| [Config + Logger](../examples/combinations/config_logger.cpp) | 改变日志级别，再载入无效配置，确认上一次有效配置仍在使用 |
| [ThreadPool + EventBus](../examples/combinations/pool_bus.cpp) | 用 `tryPost` 提交任务。队列满时允许拒绝，退出时核对接收数和投递数 |
| [ThreadPool + StateMachine](../examples/combinations/pool_state.cpp) | 让运行时借用线程池，排空事件后读取最终状态 |
| [ThreadPool + SqlitePool](../examples/combinations/pool_sqlite.cpp) | 限时等待写连接，在工作线程内提交事务，用 `future::get` 传递错误并检查写入结果 |

若只构建了部分模块，CMake 会跳过缺少依赖的组合。独立构建示例可以检查安装包是否完整。

```bash
cmake --install build/linux-ninja-debug --prefix "$PWD/build/prefix-debug"
cmake -S examples/combinations -B build/combinations -G Ninja -DCMAKE_PREFIX_PATH="$PWD/build/prefix-debug"
cmake --build build/combinations
ctest --test-dir build/combinations --output-on-failure
```

## 在应用里接入

假设已有目标 `app`，为它声明必需组件即可。Core 和线程依赖会自动传递。

```cmake
find_package(NovaInfra 0.3 CONFIG REQUIRED COMPONENTS ThreadPool EventBus)
target_link_libraries(app PRIVATE NovaInfra::ThreadPool NovaInfra::EventBus)
```

先创建线程池，再创建依赖它的总线。把订阅对象和回调访问的数据保留到总线排空之后，最后关闭线程池。
[完整服务](novamonitor.zh-CN.md) 展示了配置监听、采样、数据库写入和退出的先后顺序。

## 从 0.2 升级到 0.3

1. 将 0.3 安装到新前缀，为使用方新建构建目录。更新 `CMAKE_PREFIX_PATH`，检查缓存中的 `NovaInfra_DIR`。
2. 把 `find_package(NovaInfra 0.2 ...)` 改为上面的 0.3 写法。0.x 使用 `SameMinorVersion`，指定 0.2 会排除 0.3。
3. 若曾直接包含 `NovaInfraTargets.cmake`，改用 `find_package`。导出文件已按组件拆分。列出所有直接使用的模块，省略组件列表则加载全部已安装模块。Logger 需要与构建时匹配的 fmt 主版本，SqlitePool 需要对应的数据库后端。
4. 公共模块 API 和目标名称保持不变。默认 ABI 命名空间从 `v0_2` 变为 `v0_3`，动态库后缀从 `.so.0.2` 变为 `.so.0.3`。用相同的 ABI 选项重新编译应用及依赖 NovaInfra 的库，部署时一并更新。
