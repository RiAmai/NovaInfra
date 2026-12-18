# NovaInfra Config Module

**English** | [简体中文](config.zh-CN.md)

`NovaInfra::Config` is NovaInfra's C++17 configuration loading module. It merges TOML files, environment variables and command-line arguments into an immutable configuration snapshot validated against a Schema.

Features:

- Configuration sources have a clear, fixed precedence.
- Several TOML files can be layered in order.
- Default values, required fields, type checks, range checks and custom validators.
- A failed load returns all diagnostics at once.
- Once published, a snapshot can be read by many threads at the same time.
- Optional polling of configuration files, with an atomic snapshot swap after successful validation.
- Public headers do not expose toml++ types.
- Supports `NOVAINFRA_NO_EXCEPTIONS=ON` builds.

Config does not provide a remote configuration center, writing configuration files back, encrypted storage or a global singleton. The application manages the lifetime of
`ConfigManager` and decides how the loaded configuration is applied to Logger, ThreadPool or other modules.

## Module architecture

Config turns several external sources into one immutable `Snapshot` validated against the Schema. Load and reload share the same
build pipeline; the file watcher only triggers reloads and does not change the merge rules.

```mermaid
flowchart LR
    Defaults[Schema defaults]
    Files[TOML files]
    Env[Environment variables]
    Args[Command-line arguments]
    Merge[Merge Values by precedence]
    Validate[Schema type and constraint validation]
    Snapshot[Immutable Snapshot]
    Watch[File polling thread]
    Callback[ChangeCallback]

    Defaults --> Merge
    Files --> Merge
    Env --> Merge
    Args --> Merge
    Merge --> Validate
    Validate -->|success| Snapshot
    Watch -->|trigger reload| Files
    Snapshot --> Callback
    Validate -->|failure, keep old snapshot| Callback
```

### Components and data flow

- `Schema` stores field types, default values, required flags, range/length/enumeration constraints, custom validators and secret-field flags.
- `Value` is an internal tree that does not expose toml++ types. It supports scalars, arrays and objects; objects merge recursively, and scalars and arrays are replaced as a whole.
- `ConfigManager::buildSnapshot()` reads files, environment variables and the command line in that order, then performs type conversion, source merging, default injection and validation.
- `Snapshot` holds the published configuration tree. It only offers reads and redacted output; callers cannot modify published content.
- `startWatching()` creates a dedicated polling thread that triggers reloads based on file changes and the debounce setting; the watcher thread never modifies the current snapshot directly.

Sources are merged in the order `Schema defaults < TOML files < environment variables < command-line arguments`. If any source has a syntax, read, type or
constraint error, the build returns aggregated diagnostics and never publishes a partial snapshot.

### Concurrency, lifetime and failure handling

`ConfigManager::Impl` serialises builds with a reload mutex and replaces the current
`shared_ptr<const Snapshot>` through an atomic shared pointer. Readers obtain the snapshot atomically, and later queries do not need the Manager lock; during a reload, readers keep seeing the old snapshot.
The watcher thread is owned by `ConfigManager`; the destructor and `stopWatching()` wake it and join it. The watch callback runs after the result is published.
An exception thrown by a validator or callback stops watching and is stored in `watchFailure()`; ordinary parse or validation errors are reported through the callback and watching continues.

### Dependency boundaries

Config depends on `NovaInfra::Core`, the C++17 thread library and toml++. toml++ is used only inside the module; the public API uses
`Value`, `Schema`, `Snapshot` and `Result`. Config does not depend on Logger, ThreadPool or EventBus.

## Quick start

### Define a Schema

Declare required keys with `Schema::required<T>()` and optional keys with defaults with `Schema::optional<T>()`.
Configuration keys are dot-separated hierarchical paths:

```cpp
#include <novainfra/config/config.h>

#include <cstdint>
#include <string>

novainfra::config::Schema schema;
schema.required<std::int64_t>("server.port", novainfra::config::FieldConstraints{1, 65535, {}, {}, {}});
schema.optional<std::string>("server.host", "127.0.0.1");
schema.optional<bool>("server.tls", false);
```

`server.port` corresponds to the `port` field in the TOML `[server]` table.

### Load the configuration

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

`ConfigManager::load()` returns `Result<ConfigManager>`. On success, the files have been read, the sources merged,
defaults injected and the Schema validated; on failure you never get a partially built Manager.

### Example configuration file

`app.toml`:

```toml
[server]
host = "0.0.0.0"
port = 8080
tls = false
```

At startup, environment variables or the command line can override values from the file:

```bash
APP_SERVER__PORT=9090 ./my_app --server.tls=true
```

The result: `server.host` comes from TOML, `server.port` from the environment variable and `server.tls` from the command line.

## Configuration sources and precedence

Config merges sources in the following order; later sources override earlier ones:

```text
Schema defaults < TOML files < environment variables < command-line arguments
```

### Schema defaults

A default is injected only when the key is absent:

```cpp
schema.optional<std::int64_t>("server.port", 8080);
```

If TOML, an environment variable or the command line provides `server.port`, that value overrides `8080`.
If an existing parent node is not an object (for example `server = "broken"`), default injection returns `TYPE_MISMATCH` and keeps the original parent node.

### Multiple TOML files

Files are read and merged in the order given; a later file overrides an earlier one:

```cpp
std::vector<novainfra::config::FileSpec> files{
    {"config.toml", true},
    {"config.production.toml", false},
    {"config.local.toml", false},
};

auto loaded = novainfra::config::ConfigManager::load(std::move(schema), files);
```

Meaning of `FileSpec::required`:

- `true`: loading fails if the file does not exist or cannot be read.
- `false`: a missing file is treated as empty configuration and loading continues; if the file exists but has a TOML syntax error, loading still fails.

An optional file that exists but cannot be read, or a path that points to a directory, returns `FILE_READ` instead of being treated as missing.
A missing required file returns `FILE_NOT_FOUND`.

Objects merge recursively; scalars and arrays are replaced as a whole, not merged element by element:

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

After merging, both `server.host` and the new `server.port` are present.

### Environment variables

When `envPrefix` is given, Config reads environment variables whose names start with that prefix (case-sensitive). After the prefix is removed,
a double underscore `__` separates levels, a single `_` stays part of the key, and the name is converted to lower case.
This is the same convention as ASP.NET Core and pydantic-settings:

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

A prefixed variable that matches no Schema key (including keys under an `allowUnknown()` prefix and child keys of a `Value` field) is **ignored**
and does not make `load()`/`reload()` fail. Container platforms inject such variables automatically; for example Kubernetes injects
`<SERVICE>_PORT=tcp://...` for every Service in the same namespace. If a service name happens to equal the prefix (`APP_PORT`), strict handling would stop
the application from starting. Ignored variables are recorded as `Severity::WARNING` diagnostics:

- After a successful load, read them with `Snapshot::warnings()`; logging them at startup is recommended.
- After a failed load, they follow the errors in `Error::diagnostics`, and `Error::message()` labels them `[Config Warning - ...]`.
  For example, when a misspelled variable leaves a required key missing, the error output also names the ignored variable.

Diagnostics contain only the variable name, never its value. If a variable still uses the 0.1 single-underscore spelling (`APP_SERVER_PORT`) and its dotted form is a declared
key, the warning suggests the new spelling `APP_SERVER__PORT`. A variable that is empty after removing the prefix or contains an empty level (such as `APP____X`, or one that starts or ends
with `__`) is also ignored, with an `INVALID_VALUE` warning.

Two cases return a `DUPLICATE_KEY` error: two variables that differ only in case map to the same key (`APP_SERVER__PORT` and
`APP_server__port`), or one variable is the parent path of another (`APP_PLUGIN` and `APP_PLUGIN__NAME`).
The order in which environment variables are read is undefined, so there is no way to decide which value should win.

Environment variables are read once, on the thread that calls `load()` or `reload()`. Reloads triggered by the file watcher reuse the environment read by the most recent
`load()`/`reload()` and do not access the process environment, so they do not race with `setenv()` on application threads;
after changing environment variables, call `reload()` explicitly for the change to take effect. `setenv()` still must not run concurrently with `load()`/`reload()` themselves;
this is a limitation of the POSIX environment interface.

Environment values are converted according to the type declared in the Schema: strings are kept as is; integers accept decimal and `0x` hexadecimal;
floating-point values are parsed in floating-point format; booleans accept `true/false`, `yes/no`, `on/off` and `1/0`.

Integers must fit entirely in the 64-bit range of the declared type, and unsigned integers do not accept a minus sign. Floating-point values reject NaN, infinity and overflowing values;
invalid values return `TYPE_MISMATCH`. Command-line overrides go through the same checks.

If a declared field cannot be converted, a `TYPE_MISMATCH` diagnostic is returned; the default is never used silently.

### Command-line arguments

Config parses command-line arguments starting at `argv[1]` and supports these forms:

```bash
./my_app --server.port=9090
./my_app --set server.port=9090
./my_app --no-server.tls
```

- `--key=value`: set one configuration key.
- `--set key=value`: set one configuration key explicitly.
- `--no-key`: set a boolean configuration key to `false`.
- `--`: stop Config argument parsing; the remaining arguments are left to the application.

The current implementation requires `=` for arguments with a value. For example, `--server.port 9090` is not treated as a configuration override.
A missing `=`, `--set` without a following value and similar cases return an `INVALID_COMMAND_LINE` diagnostic.

## TOML data types

Config's internal `Value` supports null, boolean, signed integer, unsigned integer, floating point, string, array and object.

```toml
enabled = true
workers = 4
timeout = 2.5
name = "novainfra"
hosts = ["127.0.0.1", "127.0.0.2"]

[database]
path = "data/app.db"
```

TOML is parsed by toml++ 3.4.0. Syntax errors include the file path, line, column and the parser's diagnostic.
Config never downgrades a broken file to empty configuration.

TOML date, time and date-time values are converted to RFC 3339 text strings (such as `1979-05-27`, `07:32:00.5`,
`1979-05-27T00:32:00.999999-07:00`); declare the corresponding Schema fields as `std::string`. Version 0.1 converted these values to null.

A quoted key containing dots (`"server.port" = 8080`) refers to the same path as `server.port` and is expanded into nested keys when loaded.
Defining the same key both ways in one file, or when the parent key is already a scalar (`server = 1` and `"server.port" = 8080`),
returns `DUPLICATE_KEY` with line and column. An empty key name or one with an empty level (`"a..b"`) returns `INVALID_VALUE`.
Keys with the same name in different files still override each other in file order.

## Schema validation

### Required keys and defaults

```cpp
schema.required<std::string>("database.path");
schema.optional<std::int64_t>("database.pool_size", 4);
```

Loading fails when `database.path` is missing; when `database.pool_size` is missing, `4` is injected.

### Numeric ranges

```cpp
schema.required<std::int64_t>(
    "server.port", novainfra::config::FieldConstraints{1, 65535, {}, {}, {}});

schema.optional<double>(
    "server.timeout_seconds", 5.0, novainfra::config::FieldConstraints{0.1, 300.0, {}, {}, {}});
```

A failed range check returns `INVALID_VALUE`. Range constraints are stored as `double`; integer comparisons keep the integer's own precision,
but the bounds themselves are limited by what `double` can represent. A NaN bound also returns `INVALID_VALUE`.

### String constraints and enumerations

```cpp
novainfra::config::FieldConstraints modeConstraints;
modeConstraints.minLength = 1;
modeConstraints.maxLength = 16;
modeConstraints.allowed = {"development", "production"};

schema.optional<std::string>(
    "runtime.mode", "development", modeConstraints);
```

`minLength` and `maxLength` apply to strings; `allowed` currently matches whole strings.

Each path may be declared only once. On a duplicate declaration the first one wins, and `validate()` (as well as `load()`/`reload()`) returns
`DUPLICATE_KEY`, so the type or constraints of the later declaration are not silently ignored.

### Custom validators

A validator receives the `Value` after source merging and type conversion. Return an empty `std::optional` to pass, or a string with the reason for failure:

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

### Unknown keys

By default, a leaf key not declared in the Schema causes an `UNKNOWN_KEY` error:

```toml
unexpected = true
```

If the application needs to keep plugin or extension fields, it can allow a prefix explicitly:

```cpp
schema.allowUnknown("plugin");
```

This allows only keys at `plugin` and under `plugin.*`; other unknown keys are still errors. An empty prefix allows every unknown key,
but makes typos harder to catch, so production configuration should usually keep the default strict mode.

If a whole object is parsed by the application itself, declare `schema.required<novainfra::config::Value>("plugin")`.
Child keys under `plugin` then count as declared; other paths still need their own declaration or an allowed prefix.

### Secret fields

A field can be marked as secret when it is registered:

```cpp
schema.required<std::string>("database.password", {}, true);
```

Secret-field metadata can be queried with `Schema::isSecret()`. Debug output should use the snapshot's default redacted form so that credentials
do not end up in logs or error reports. The application can still read the original value explicitly with `Snapshot::get<std::string>()`.

## Reading snapshots

### Typed reads

```cpp
const auto snapshot = manager.snapshot();

auto host = snapshot.get<std::string>("server.host");
auto port = snapshot.get<int>("server.port");
auto tls = snapshot.get<bool>("server.tls");

if (!port) {
    std::cerr << port.error().message() << '\n';
}
```

`Snapshot::get<T>()` supports strings, booleans, signed integers, unsigned integers and floating-point values. Integer reads check the bounds of the target type;
for example, with a configured value of `5000000000`, `get<int>()` returns `TYPE_MISMATCH` while `get<std::int64_t>()` reads it normally.
Floating-point reads accept integer values; non-finite values, values outside the target type's range, or values that underflow to zero return `TYPE_MISMATCH`.

### Generic Value access

For dynamic or extension configuration, read a `Value`:

```cpp
auto plugin = snapshot.get<novainfra::config::Value>("plugin");
if (plugin) {
    std::cout << plugin.value().toString(false) << '\n';
}
```

`Value::toString()` replaces every string with `"<redacted>"` by default; pass `false` explicitly for the original text. `Value` carries no
Schema secret-field information, so it does not mask secret numbers or booleans; use `Snapshot::dump()` to redact by secret flag.

`find()`, `contains()`, `get<T>()` and `Value::find()`/`at()`/`operator[]` accept `std::string_view`,
look up the path one dot-separated segment at a time and do not allocate. Empty segments in a path are skipped (`a..b` is the same as `a.b`).

Also available:

```cpp
snapshot.contains("server.port");
snapshot.find("server.port");
snapshot.root();
snapshot.dump();
```

`dump()` masks every string by default, and masks numbers, booleans, arrays or whole subtrees according to the Schema's `secret` flag; `dump(false)` prints the original values. Quotes, backslashes and control characters in object keys and strings are escaped.
Redaction also covers TOML keys that contain literal dots; for example, the secret path `credentials.pin` masks both the nested key and the literal key `"credentials.pin"`.

`find()` returns `nullptr` when the key is not found.

### Snapshot lifetime

Snapshots share the immutable configuration tree and the secret-field metadata, so copying a snapshot and calling `ConfigManager::snapshot()` are O(1). Later reloads of the Manager do not modify a snapshot you already hold. Several threads can read the snapshots they hold at the same time without an extra configuration lock. The internal layout of snapshots has changed, so applications must be recompiled after upgrading.

## Errors and diagnostics

Config's core API reports configuration errors through `Result<T>` and does not rely on exceptions:

```cpp
auto loaded = novainfra::config::ConfigManager::load(std::move(schema), files);
if (!loaded) {
    for (const auto &diagnostic : loaded.error().diagnostics) {
        std::cerr << diagnostic.message << '\n';
    }
}
```

`Error::message()` formats all diagnostics as multi-line text. A diagnostic contains the error category, the related configuration path, the source, the TOML line and column, and a description for the caller.

`ErrorCode` enumerators follow the project-wide convention of upper-case snake case. Common error codes:

| Error code | Meaning |
|---|---|
| `FILE_NOT_FOUND` | A required TOML file does not exist |
| `FILE_READ` | A TOML file exists but cannot be read or is not a regular file |
| `PARSE` | TOML syntax parsing failed |
| `INVALID_COMMAND_LINE` | Malformed command line |
| `TYPE_MISMATCH` | A source value does not match the Schema type |
| `MISSING_REQUIRED` | A required key is missing |
| `INVALID_VALUE` | Range, length or custom validation failed |
| `UNKNOWN_KEY` | An undeclared configuration key appeared; only a warning for environment variables |
| `DUPLICATE_KEY` | A key defined twice in one file, conflicting environment variables, or a duplicate Schema declaration |
| `RELOAD_FAILED` | Reload failed because the Manager state is invalid |

Diagnostics whose `Diagnostic::severity` is `Severity::WARNING` do not cause a failure; see the "Environment variables" section.

One load collects every Schema validation problem. For example, if the configuration is missing two required fields and contains one unknown key, the caller sees all three diagnostics at once and does not have to restart the program repeatedly.

## Reloading and file watching

### Explicit reload

```cpp
auto result = manager.reload();
if (!result) {
    std::cerr << "reload failed: " << result.error().message() << '\n';
}
```

`reload()` rereads every TOML file, the environment variables and the command-line source, then repeats merging, default injection and Schema validation. On failure the old snapshot is kept; on success the current snapshot is replaced in one step.

### Polling watcher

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

The watcher uses the standard library to poll the modification time and size of the configuration files and does not depend on inotify. After detecting a change it waits for the debounce time, checks the files again and runs a full reload:

1. Read all configuration sources.
2. Merge the configuration tree.
3. Inject defaults.
4. Run all Schema validation.
5. Atomically replace the snapshot once everything succeeded.

If any step fails, the old snapshot is not replaced and the diagnostics are reported through the callback's `error` parameter. An `error` of `nullptr` means the reload succeeded.
Without a callback, the watcher still publishes the new snapshot after successful validation.

A failed reload is retried at every following polling interval, even if the files appear unchanged. The watcher may have read a file that an editor or
deployment tool had only half written, and the final write may fall within the same timestamp resolution with an unchanged file size. If a retry fails again and the files have not changed, the callback is not
called again; when a retry succeeds, the callback receives `error == nullptr`. The watcher thread does not read the process environment; see the "Environment variables" section.

`WatchOptions::interval` must be greater than zero and `debounce` must not be negative; invalid options make `startWatching()` return
`INVALID_VALUE`. Stopping the watcher wakes the waiting thread without waiting for a full polling interval.

In builds with exceptions, automatic watching stops if the watch callback throws; the exception is available through
`manager.watchFailure()` (of type `std::exception_ptr`). Successfully starting the watcher again clears the old exception.
A successfully reloaded snapshot is published before the callback is called, so a callback exception does not roll it back. The application should decide from the exception whether to resume watching,
and deal with any application-side configuration the callback may not have finished applying.

To stop watching:

```cpp
manager.stopWatching();
```

The Manager destructor also stops the watcher thread. A callback may call `stopWatching()` to request a stop; while the old watcher thread has not exited yet,
`startWatching()` returns `RELOAD_FAILED`. The watch callback runs on the watcher thread, so keep it short and do not perform slow file or network operations in it.

Several external threads may call `stopWatching()` concurrently: one call performs the join, and the others wait for the cleanup to finish and then return,
without joining a watcher thread that was restarted afterwards. Starting the watcher while a stop is in progress returns `RELOAD_FAILED`; the caller can retry after the stop completes.
If another thread has already restarted the watcher successfully, `watching()` may be `true` when the earlier `stopWatching()` returns.

## Build and test

### Building inside the NovaInfra repository

```bash
cmake --preset linux-ninja-debug
cmake --build --preset build-linux-ninja-debug -j2
ctest --test-dir build/linux-ninja-debug -R '^Config' --output-on-failure
```

The Config module is controlled by `NOVAINFRA_ENABLE_CONFIG` and its examples by `NOVAINFRA_CONFIG_BUILD_EXAMPLES`:

```bash
cmake -S . -B build/config \
  -DNOVAINFRA_ENABLE_CONFIG=ON \
  -DNOVAINFRA_CONFIG_BUILD_EXAMPLES=ON
```

### Using it from an external project

```cmake
find_package(NovaInfra 0.3 CONFIG REQUIRED COMPONENTS Config)

add_executable(my_app main.cpp)
target_link_libraries(my_app PRIVATE NovaInfra::Config)
```

If the install directory is not on the system search path, set `CMAKE_PREFIX_PATH`. Config's public headers live at paths such as
`<novainfra/config/config.h>`. toml++ is a private build dependency of Config and is compiled into the library, so the application does not need to
include or link toml++ directly, and it does not conflict with a toml++ the application uses itself.

### Builds without exceptions

```bash
cmake -S . -B build/no-exceptions \
  -DNOVAINFRA_NO_EXCEPTIONS=ON \
  -DNOVAINFRA_ENABLE_CONFIG=ON
cmake --build build/no-exceptions --target novainfra_config
```

Config reports load, validation, read and reload errors through `Result` and does not rely on exceptions. Applications should check the return values of `load()`, `reload()`,
`startWatching()` and `Snapshot::get<T>()`.

## Recommendations and current limitations

For production:

- Set range constraints on resource fields such as network ports, timeouts and thread counts.
- Mark credentials such as passwords and tokens as secret fields, and do not write `dump(false)` to ordinary logs.
- Put environment-specific differences in environment variables or a separate TOML override file.
- Declare configuration that must exist with `required<T>()` so a missing value is not discovered deep inside business code.
- Use hot reload only for configuration that can be reapplied safely; the application should reject changes to fields that cannot change at runtime, or trigger a restart.

The current version does not include:

- JSON, YAML or INI file sources.
- A remote configuration center or Etcd/Consul integration.
- Writing configuration files back or secure persistence.
- Encrypted storage and key rotation.
- Reflection-based automatic binding for C++.
- Coordination of configuration changes across processes.

## Tools and benchmarks

`NOVAINFRA_CONFIG_BUILD_TOOLS=ON` builds the template generator and the validator. Both tools contain built-in webserver and database-service example Schemas; applications need to replace them with their own Schema. The fully commented template is meant to be filled in by the user, and it fails validation while required keys are still commented out.

`NOVAINFRA_CONFIG_BUILD_BENCHMARKS=ON` builds `novainfra_config_benchmarks`; `NOVAINFRA_BUILD_BENCHMARKS=ON` also enables it (the old `BUILD_BENCHMARKS` switch is mapped to it with a deprecation warning). The benchmarks cover a full configuration load, obtaining a snapshot, queries on a cached snapshot, reload and multi-threaded reads, and exit with a non-zero status if any scenario fails. Per-iteration measurements report P50/P95/P99, and the timing overhead is included in the results.
