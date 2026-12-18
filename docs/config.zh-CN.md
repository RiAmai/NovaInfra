# NovaInfra Config 模块文档

[English](config.md) | **简体中文**

`NovaInfra::Config` 是 NovaInfra 的 C++17 配置加载模块，负责把 TOML 文件、环境变量和命令行参数合并为经过 Schema 校验的不可变配置快照。

模块特点：

- 配置来源有明确且固定的优先级。
- 支持多个 TOML 文件按顺序叠加。
- 支持默认值、必填字段、类型检查、范围检查和自定义校验器。
- 加载失败时一次返回全部诊断信息。
- 快照发布后，多个线程可以同时读取。
- 可选轮询配置文件，并在校验成功后原子替换快照。
- 公共头文件不暴露 toml++ 类型。
- 支持 `NOVAINFRA_NO_EXCEPTIONS=ON` 构建。

Config 不负责远程配置中心、配置文件写回、加密存储或全局单例。应用负责管理
`ConfigManager` 的生命周期，并决定读取到的配置如何应用到 Logger、ThreadPool 或其他模块。

## 模块架构

Config 把多个外部来源转换成一个经过 Schema 校验的不可变 `Snapshot`。加载和重载都复用同一条
构建管线；文件监听器只负责触发重载，不改变配置合并规则。

```mermaid
flowchart LR
    Defaults[Schema 默认值]
    Files[TOML 文件]
    Env[环境变量]
    Args[命令行参数]
    Merge[按优先级合并 Value]
    Validate[Schema 类型与约束校验]
    Snapshot[不可变 Snapshot]
    Watch[文件轮询线程]
    Callback[ChangeCallback]

    Defaults --> Merge
    Files --> Merge
    Env --> Merge
    Args --> Merge
    Merge --> Validate
    Validate -->|成功| Snapshot
    Watch -->|触发 reload| Files
    Snapshot --> Callback
    Validate -->|失败，保留旧快照| Callback
```

### 组件职责与数据流

- `Schema` 保存字段类型、默认值、必填标记、范围/长度/枚举约束、自定义校验器和敏感字段标记。
- `Value` 是不暴露 toml++ 类型的内部树，支持标量、数组和对象；对象递归合并，标量和数组整体覆盖。
- `ConfigManager::buildSnapshot()` 依次读取文件、环境变量和命令行，执行类型转换、来源合并、默认值注入和校验。
- `Snapshot` 持有发布后的配置树，只提供读取和脱敏输出，不允许调用方修改已发布内容。
- `startWatching()` 创建独立轮询线程，根据文件变化和 debounce 设置调用重载；监听线程不直接修改当前快照。

来源合并顺序为 `Schema 默认值 < TOML 文件 < 环境变量 < 命令行参数`。任一来源出现语法、读取、类型或
约束错误时，构建返回聚合诊断，不发布半成品快照。

### 并发、生命周期与失败处理

`ConfigManager::Impl` 用重载互斥量串行化构建，并通过原子共享指针替换当前的
`shared_ptr<const Snapshot>`。读取方原子地取得快照，之后的查询不需要 Manager 锁；重载期间读取方继续看到旧快照。
监听线程由 `ConfigManager` 管理，析构或调用 `stopWatching()` 时会唤醒并 join 该线程。监听回调在结果发布后调用。
校验器或回调抛出的异常会停止监听，异常保存在 `watchFailure()` 中；普通的解析或校验错误通过回调返回，监听继续运行。

### 依赖边界

Config 依赖 `NovaInfra::Core`、C++17 线程库和 toml++。toml++ 只在模块内部使用，公共 API 使用
`Value`、`Schema`、`Snapshot` 和 `Result`；Config 不依赖 Logger、ThreadPool 或 EventBus。

## 快速开始

### 定义 Schema

使用 `Schema::required<T>()` 声明必填项，使用 `Schema::optional<T>()` 声明带默认值的可选项。
配置键使用点分隔的层级路径：

```cpp
#include <novainfra/config/config.h>

#include <cstdint>
#include <string>

novainfra::config::Schema schema;
schema.required<std::int64_t>("server.port", novainfra::config::FieldConstraints{1, 65535, {}, {}, {}});
schema.optional<std::string>("server.host", "127.0.0.1");
schema.optional<bool>("server.tls", false);
```

`server.port` 对应 TOML `[server]` 表中的 `port` 字段。

### 加载配置

```cpp
#include <novainfra/config/config.h>

#include <iostream>
#include <utility>
#include <vector>

int main(int argc, const char **argv)
{
    novainfra::config::Schema schema;
    schema.required<std::int64_t>("server.port", novainfra::config::FieldConstraints{1, 65535, {}, {}, {}});
    schema.optional<std::string>("server.host", "127.0.0.1");

    std::vector<novainfra::config::FileSpec> files{{"app.toml", true}};
    auto loaded = novainfra::config::ConfigManager::load(
        std::move(schema), files, "APP_", argc, argv);

    if (!loaded) {
        std::cerr << loaded.error().message() << '\n';
        return 1;
    }

    const auto snapshot = loaded.value().snapshot();
    auto port = snapshot.get<int>("server.port");
    if (!port) {
        std::cerr << port.error().message() << '\n';
        return 1;
    }

    std::cout << "server port: " << port.value() << '\n';
}
```

`ConfigManager::load()` 返回 `Result<ConfigManager>`。成功时，配置已经完成文件读取、来源合并、
默认值注入和 Schema 校验；失败时不会得到半成品 Manager。

### 配置文件示例

`app.toml`：

```toml
[server]
host = "0.0.0.0"
port = 8080
tls = false
```

启动时可以使用环境变量或命令行覆盖文件中的值：

```bash
APP_SERVER__PORT=9090 ./my_app --server.tls=true
```

最终结果为：`server.host` 来自 TOML，`server.port` 来自环境变量，`server.tls` 来自命令行。

## 配置来源和优先级

Config 按以下顺序合并来源，后面的来源覆盖前面的来源：

```text
Schema 默认值 < TOML 文件 < 环境变量 < 命令行参数
```

### Schema 默认值

默认值只在对应键不存在时注入：

```cpp
schema.optional<std::int64_t>("server.port", 8080);
```

如果 TOML、环境变量或命令行提供了 `server.port`，这些值会覆盖 `8080`。
如果已有父节点不是对象（例如 `server = "broken"`），默认值注入会返回 `TYPE_MISMATCH`，保留原父节点。

### 多个 TOML 文件

文件按照传入顺序读取和合并，后一个文件覆盖前一个文件：

```cpp
std::vector<novainfra::config::FileSpec> files{
    {"config.toml", true},
    {"config.production.toml", false},
    {"config.local.toml", false},
};

auto loaded = novainfra::config::ConfigManager::load(std::move(schema), files);
```

`FileSpec::required` 的含义：

- `true`：文件不存在或无法读取时加载失败。
- `false`：文件不存在时视为空配置继续加载；如果文件存在但 TOML 语法错误，仍然加载失败。

可选文件存在但无法读取，或路径指向目录时，会返回 `FILE_READ`，不会按文件缺失处理。
必需文件不存在返回 `FILE_NOT_FOUND`。

对象递归合并，标量和数组整体替换，不逐元素合并：

```toml
# config.toml
[server]
host = "127.0.0.1"
port = 8080
```

```toml
# config.production.toml
[server]
port = 443
```

合并后同时保留 `server.host` 和新的 `server.port`。

### 环境变量

传入 `envPrefix` 后，Config 读取名称以该前缀开头的环境变量（区分大小写）。去掉前缀后，
双下划线 `__` 表示层级分隔，单个 `_` 保留为键名的一部分，名称统一转换为小写。
这与 ASP.NET Core、pydantic-settings 的约定一致：

```cpp
auto loaded = novainfra::config::ConfigManager::load(
    std::move(schema), files, "APP_", argc, argv);
```

```text
APP_SERVER__PORT=9090          -> server.port = 9090
APP_SERVER__HOST=example       -> server.host = "example"
APP_SERVER__TLS=off            -> server.tls = false
APP_DATABASE__POOL_SIZE=16     -> database.pool_size = 16
APP_REQUEST_TIMEOUT=2.5        -> request_timeout = 2.5
```

带前缀但不对应任何 Schema 键（含 `allowUnknown()` 前缀和 `Value` 字段的子键）的变量会被**忽略**，
不会让 `load()`/`reload()` 失败。容器平台会自动注入这类变量，例如 Kubernetes 为同命名空间内每个
Service 注入 `<SERVICE>_PORT=tcp://...`；若服务名恰好与前缀相同（`APP_PORT`），按严格模式处理会导致
应用无法启动。被忽略的变量以 `Severity::WARNING` 诊断记录：

- 加载成功时通过 `Snapshot::warnings()` 读取，建议启动时写入日志；
- 加载失败时追加在 `Error::diagnostics` 的错误之后，`Error::message()` 以 `[Config Warning - ...]` 标出。
  例如变量拼写错误导致必填键缺失时，错误信息会同时指出被忽略的变量。

诊断只包含变量名，不包含变量值。仍使用 0.1 单下划线写法（`APP_SERVER_PORT`）且其点分形式是已声明
键时，警告会提示新的写法 `APP_SERVER__PORT`。去掉前缀后为空或包含空层级（如 `APP____X`、以 `__`
开头或结尾）的变量同样会被忽略，并给出 `INVALID_VALUE` 警告。

以下两种情况返回 `DUPLICATE_KEY` 错误：大小写不同的两个变量映射到同一个键（`APP_SERVER__PORT` 与
`APP_server__port`），或一个变量是另一个变量的父路径（`APP_PLUGIN` 与 `APP_PLUGIN__NAME`）。
环境变量的读取顺序未定义，无法确定哪个值应该生效。

环境变量只在调用 `load()` 或 `reload()` 的线程上读取一次。文件监听线程触发的重载复用最近一次
`load()`/`reload()` 读取到的环境变量，不访问进程环境，因此不会与应用线程上的 `setenv()` 竞争；
修改环境变量后需要显式调用 `reload()` 才会生效。`setenv()` 与 `load()`/`reload()` 本身仍不能并发调用，
这是 POSIX 环境变量接口的限制。

环境变量会根据 Schema 中声明的类型转换：字符串原样保留；整数支持十进制和 `0x` 十六进制；
浮点数按浮点格式解析；布尔值支持 `true/false`、`yes/no`、`on/off` 和 `1/0`。

整数必须完整落入声明类型的 64 位范围，无符号整数不接受负号。浮点数不接受 NaN、无穷大或溢出值；
非法值返回 `TYPE_MISMATCH`。命令行覆盖同样执行这些检查。

已声明字段无法转换时，会返回 `TYPE_MISMATCH` 诊断，不会静默使用默认值。

### 命令行参数

Config 解析从 `argv[1]` 开始的命令行参数，支持以下形式：

```bash
./my_app --server.port=9090
./my_app --set server.port=9090
./my_app --no-server.tls
```

- `--key=value`：设置一个配置键。
- `--set key=value`：显式设置一个配置键。
- `--no-key`：把布尔配置键设置为 `false`。
- `--`：停止 Config 参数解析，后面的参数由应用自行处理。

当前实现要求带值参数使用 `=`。例如 `--server.port 9090` 不会被当作配置覆盖。
缺少 `=`、`--set` 没有后续值等情况会返回 `INVALID_COMMAND_LINE` 诊断。

## TOML 数据类型

Config 的内部 `Value` 支持空值、布尔值、有符号整数、无符号整数、浮点数、字符串、数组和对象。

```toml
enabled = true
workers = 4
timeout = 2.5
name = "novainfra"
hosts = ["127.0.0.1", "127.0.0.2"]

[database]
path = "data/app.db"
```

TOML 解析由 toml++ 3.4.0 完成。语法错误会包含文件路径、行号、列号和解析器诊断信息。
Config 不会把一个错误的文件降级为空配置。

TOML 的日期、时间和日期时间值会转换为 RFC 3339 文本字符串（如 `1979-05-27`、`07:32:00.5`、
`1979-05-27T00:32:00.999999-07:00`），对应的 Schema 字段应声明为 `std::string`。0.1 版本会把这些值转换为空值。

含点号的带引号键（`"server.port" = 8080`）与 `server.port` 指向同一路径，加载时会展开为嵌套键。
同一文件中用两种写法定义同一个键，或者父键已是标量（`server = 1` 与 `"server.port" = 8080`），
返回带行列号的 `DUPLICATE_KEY`。键名为空或包含空层级（`"a..b"`）返回 `INVALID_VALUE`。
不同文件之间的同名键仍按文件顺序覆盖。

## Schema 校验

### 必填项和默认值

```cpp
schema.required<std::string>("database.path");
schema.optional<std::int64_t>("database.pool_size", 4);
```

缺少 `database.path` 时加载失败；缺少 `database.pool_size` 时注入 `4`。

### 数值范围

```cpp
schema.required<std::int64_t>(
    "server.port", novainfra::config::FieldConstraints{1, 65535, {}, {}, {}});

schema.optional<double>(
    "server.timeout_seconds", 5.0, novainfra::config::FieldConstraints{0.1, 300.0, {}, {}, {}});
```

范围校验失败返回 `INVALID_VALUE`。范围约束用 `double` 表示；比较整数时保留整数本身的精度，
但边界值仍受 `double` 的表示范围限制。边界为 NaN 时同样返回 `INVALID_VALUE`。

### 字符串约束和枚举

```cpp
novainfra::config::FieldConstraints modeConstraints;
modeConstraints.minLength = 1;
modeConstraints.maxLength = 16;
modeConstraints.allowed = {"development", "production"};

schema.optional<std::string>(
    "runtime.mode", "development", modeConstraints);
```

`minLength` 和 `maxLength` 适用于字符串，`allowed` 目前按完整字符串匹配。

同一路径只能声明一次。重复声明时第一次声明生效，`validate()`（以及 `load()`/`reload()`）返回
`DUPLICATE_KEY`，避免后一次声明的类型或约束被悄悄忽略。

### 自定义校验器

校验器接收已经完成来源合并和类型转换的 `Value`。返回空 `std::optional` 表示通过，返回字符串表示失败原因：

```cpp
schema.required<std::string>(
    "database.path",
    {},
    false,
    [](const novainfra::config::Value &value) -> std::optional<std::string> {
        const auto *path = std::get_if<std::string>(&value.storage());
        if (path && path->find(".db") != std::string::npos) {
            return std::nullopt;
        }
        return "database.path must point to a .db file";
    });
```

### 未知键

默认情况下，Schema 未声明的叶子键会导致 `UNKNOWN_KEY` 错误：

```toml
unexpected = true
```

如果应用需要保留插件或扩展字段，可以显式允许一个前缀：

```cpp
schema.allowUnknown("plugin");
```

这只放行 `plugin` 和 `plugin.*` 下的键，其他未知键仍然报错。传入空前缀会放行所有未知键，
但这样更难发现拼写错误，生产配置通常应保持默认的严格模式。

如果整个对象需要由业务自行解析，可声明 `schema.required<novainfra::config::Value>("plugin")`。
此时 `plugin` 下的子键也被视为已声明，其他路径仍需单独声明或允许。

### 敏感字段

注册字段时可以把它标记为敏感字段：

```cpp
schema.required<std::string>("database.password", {}, true);
```

敏感字段元数据可通过 `Schema::isSecret()` 查询。调试输出应使用快照默认的脱敏形式，避免把凭据
写入日志或错误报告。应用仍然可以通过 `Snapshot::get<std::string>()` 显式读取原始值。

## 读取快照

### 类型化读取

```cpp
const auto snapshot = manager.snapshot();

auto host = snapshot.get<std::string>("server.host");
auto port = snapshot.get<int>("server.port");
auto tls = snapshot.get<bool>("server.tls");

if (!port) {
    std::cerr << port.error().message() << '\n';
}
```

`Snapshot::get<T>()` 支持字符串、布尔值、有符号整数、无符号整数和浮点数。整数读取会检查目标类型上下界；
例如配置为 `5000000000` 时，`get<int>()` 返回 `TYPE_MISMATCH`，`get<std::int64_t>()` 可正常读取。
浮点读取可以接受整数值；非有限值、超出目标类型范围或转换后下溢为零会返回 `TYPE_MISMATCH`。

### 通用 Value 访问

需要处理动态或扩展配置时，可以读取 `Value`：

```cpp
auto plugin = snapshot.get<novainfra::config::Value>("plugin");
if (plugin) {
    std::cout << plugin.value().toString(false) << '\n';
}
```

`Value::toString()` 默认把所有字符串替换为 `"<redacted>"`，需要原文时显式传入 `false`。`Value` 不携带
Schema 的敏感字段信息，因此不会掩盖敏感的数字或布尔值；需要按敏感标记脱敏时使用 `Snapshot::dump()`。

`find()`、`contains()`、`get<T>()` 和 `Value::find()`/`at()`/`operator[]` 接受 `std::string_view`，
按点号逐段查找，不分配内存。路径中的空段会被跳过（`a..b` 等同于 `a.b`）。

也可以使用：

```cpp
snapshot.contains("server.port");
snapshot.find("server.port");
snapshot.root();
snapshot.dump();
```

`dump()` 默认掩盖所有字符串，并按 Schema 的 `secret` 标记掩盖数字、布尔值、数组或整个子树；`dump(false)` 输出原值。对象键和字符串中的引号、反斜线及控制字符会转义。
脱敏也覆盖 TOML 中含字面点号的键；例如敏感路径 `credentials.pin` 会同时掩盖嵌套键和字面键 `"credentials.pin"`。

`find()` 找不到键时返回 `nullptr`。

### 快照生命周期

快照共享不可变的配置树和敏感字段元数据，复制快照和调用 `ConfigManager::snapshot()` 的复杂度为 O(1)。Manager 之后的 reload 不会修改已经取得的快照。多个线程可以同时读取各自持有的快照，不需要额外的配置锁。快照的内部布局已经变更，升级后需要重新编译应用。

## 错误和诊断

Config 的核心 API 通过 `Result<T>` 返回配置错误，不依赖异常：

```cpp
auto loaded = novainfra::config::ConfigManager::load(std::move(schema), files);
if (!loaded) {
    for (const auto &diagnostic : loaded.error().diagnostics) {
        std::cerr << diagnostic.message << '\n';
    }
}
```

`Error::message()` 会把所有诊断格式化为多行文本。诊断包含错误类别、相关配置路径、来源、TOML 行列号和面向调用方的描述。

`ErrorCode` 枚举量遵循项目统一约定，使用全大写蛇形命名。常见错误码：

| 错误码 | 含义 |
|---|---|
| `FILE_NOT_FOUND` | 必需 TOML 文件不存在 |
| `FILE_READ` | TOML 文件存在但无法读取或不是普通文件 |
| `PARSE` | TOML 语法解析失败 |
| `INVALID_COMMAND_LINE` | 命令行格式错误 |
| `TYPE_MISMATCH` | 来源值与 Schema 类型不匹配 |
| `MISSING_REQUIRED` | 缺少必填键 |
| `INVALID_VALUE` | 范围、长度或自定义校验失败 |
| `UNKNOWN_KEY` | 出现未声明配置键；对环境变量只作为警告 |
| `DUPLICATE_KEY` | 同一文件内重复定义键、环境变量冲突或 Schema 重复声明 |
| `RELOAD_FAILED` | Manager 状态无效导致 reload 失败 |

`Diagnostic::severity` 为 `Severity::WARNING` 的诊断不会导致失败，见“环境变量”一节。

一次加载会汇总所有 Schema 校验问题。例如配置同时缺少两个必填字段并包含一个未知键时，调用方一次就能看到三条诊断，不必反复启动程序。

## 配置重载和文件监听

### 显式 reload

```cpp
auto result = manager.reload();
if (!result) {
    std::cerr << "reload failed: " << result.error().message() << '\n';
}
```

`reload()` 会重新读取全部 TOML 文件、环境变量和命令行来源，然后重新执行合并、默认值注入和 Schema 校验。失败时保留旧快照；成功时一次性替换当前快照。

### 轮询监听

```cpp
novainfra::config::WatchOptions options;
options.interval = std::chrono::milliseconds(1000);
options.debounce = std::chrono::milliseconds(200);

auto watching = manager.startWatching(
    options,
    [](const novainfra::config::Snapshot &snapshot,
       const novainfra::config::Error *error) {
        if (error) {
            std::cerr << "configuration reload failed: "
                      << error->message() << '\n';
            return;
        }
        std::cout << "configuration reloaded: "
                  << snapshot.dump() << '\n';
    });
```

监听器使用标准库轮询配置文件的修改时间和大小，不依赖 inotify。检测到变化后会等待去抖时间，再重新检查文件并执行完整 reload：

1. 读取全部配置来源。
2. 合并配置树。
3. 注入默认值。
4. 执行全部 Schema 校验。
5. 全部成功后原子替换快照。

任一步失败都不会替换旧快照，并通过回调的 `error` 参数报告诊断。回调的 `error` 为 `nullptr` 表示 reload 成功。
不传回调时，监听器仍会在校验成功后发布新快照。

失败的 reload 会在之后的每个轮询间隔重试，即使文件看起来没有变化。原因是监听器可能读到编辑器或
部署工具写了一半的文件，而最后一次写入可能落在同一个时间戳精度内，文件大小也不变。重试再次失败且文件未变化时不会
重复调用回调；重试成功时回调收到 `error == nullptr`。监听线程不读取进程环境变量，见“环境变量”一节。

`WatchOptions::interval` 必须大于零，`debounce` 不能为负；无效参数使 `startWatching()` 返回
`INVALID_VALUE`。停止监听会唤醒等待中的线程，无需等待完整轮询间隔。

在支持异常的构建中，若监听回调抛出异常，自动监听会停止；异常可通过
`manager.watchFailure()` 获取（类型为 `std::exception_ptr`）。再次成功启动监听会清除旧异常。
重载成功的快照在调用回调前就已发布，因此回调异常不会回滚该快照。应用应根据异常决定是否恢复监听，
并处理回调中可能没有做完的业务配置应用。

停止监听：

```cpp
manager.stopWatching();
```

Manager 析构时也会停止监听线程。回调中可调用 `stopWatching()` 发出停止请求；旧监听线程尚未退出时，
`startWatching()` 返回 `RELOAD_FAILED`。监听回调运行在监听线程上，应保持简短，不要执行耗时的文件或网络操作。

多个外部线程可并发调用 `stopWatching()`：一个调用负责 join，其余调用等待回收完成后返回，
不会继续 join 随后重启的监听线程。停止过程中启动监听会返回 `RELOAD_FAILED`，调用方可在停止完成后重试。
若其他线程已成功重启监听，先前的 `stopWatching()` 返回时 `watching()` 可能为 `true`。

## 构建与测试

### NovaInfra 仓库内构建

```bash
cmake --preset linux-ninja-debug
cmake --build --preset build-linux-ninja-debug -j2
ctest --test-dir build/linux-ninja-debug -R '^Config' --output-on-failure
```

Config 模块由 `NOVAINFRA_ENABLE_CONFIG` 控制，示例由 `NOVAINFRA_CONFIG_BUILD_EXAMPLES` 控制：

```bash
cmake -S . -B build/config \
  -DNOVAINFRA_ENABLE_CONFIG=ON \
  -DNOVAINFRA_CONFIG_BUILD_EXAMPLES=ON
```

### 外部项目使用

```cmake
find_package(NovaInfra 0.3 CONFIG REQUIRED COMPONENTS Config)

add_executable(my_app main.cpp)
target_link_libraries(my_app PRIVATE NovaInfra::Config)
```

如果安装目录不在系统搜索路径中，设置 `CMAKE_PREFIX_PATH`。Config 的公共头文件位于
`<novainfra/config/config.h>` 等路径。toml++ 是 Config 的私有构建依赖，已经编译进库中，应用不需要
直接包含或链接 toml++，也不会与应用自己使用的 toml++ 冲突。

### 无异常构建

```bash
cmake -S . -B build/no-exceptions \
  -DNOVAINFRA_NO_EXCEPTIONS=ON \
  -DNOVAINFRA_ENABLE_CONFIG=ON
cmake --build build/no-exceptions --target novainfra_config
```

Config 的加载、校验、读取和重载错误通过 `Result` 返回，不依赖异常。应用应检查 `load()`、`reload()`、
`startWatching()` 和 `Snapshot::get<T>()` 的返回值。

## 使用建议和当前限制

生产环境建议：

- 对网络端口、超时、线程数等资源字段设置范围约束。
- 对密码、令牌等凭据使用敏感字段标记，不把 `dump(false)` 写入普通日志。
- 把环境差异放入环境变量或单独的 TOML 覆盖文件。
- 把必须存在的配置声明为 `required<T>()`，避免运行到业务深处才发现缺少配置。
- 热加载只用于可以安全重新应用的配置；不可动态变更的字段应由应用拒绝或触发重启。

当前版本不包含：

- JSON、YAML、INI 文件源。
- 远程配置中心或 Etcd、Consul 集成。
- 配置文件写回和安全持久化。
- 加密存储和密钥轮换。
- C++ 反射式自动绑定。
- 多进程之间的配置变更协调。

## 工具和基准

`NOVAINFRA_CONFIG_BUILD_TOOLS=ON` 构建模板生成器和校验器。两个工具内置 webserver 和 database-service 示例 Schema，应用需要换成自己的 Schema。全注释模板供用户填写，必填项仍处于注释状态时无法通过校验。

`NOVAINFRA_CONFIG_BUILD_BENCHMARKS=ON` 构建 `novainfra_config_benchmarks`，也可以用 `NOVAINFRA_BUILD_BENCHMARKS=ON` 统一开启（旧开关 `BUILD_BENCHMARKS` 会被映射过来，并输出弃用警告）。基准覆盖完整配置加载、获取快照、在已缓存快照上查询、重载和多线程读取，任一场景失败时以非零状态退出。逐次测量的结果输出 P50/P95/P99，计时开销包含在结果内。
