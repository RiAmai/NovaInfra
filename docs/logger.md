# NovaInfra Logger Module

**English** | [简体中文](logger.zh-CN.md)

NovaInfra Logger is the logging module of NovaInfra. It provides synchronous and asynchronous logging,
console and file output, formatting, level filtering, default logger management and extension points.
This document covers how to use the public API and where its limits are.

## Feature overview

NovaInfra Logger currently supports:

- Synchronous loggers and asynchronous loggers backed by a bounded queue
- Console, plain file and size-based rotating file sinks
- Thread-safe `Mt` sinks and `St` sinks without an internal lock
- fmt-style argument formatting and configurable output patterns
- Two-level filtering (logger and sink) and an automatic flush level
- Explicit logger macros, default logger macros and compile-time log pruning
- A Registry for the default logger, named loggers and global configuration
- Backtrace buffers, file lifecycle callbacks and error handlers
- Custom sinks and formatters

The module requires Linux and C++17. It does not coordinate several processes writing to the same file,
and an asynchronous logger with several workers does not guarantee the processing order between messages.

## Module architecture

```mermaid
flowchart LR
    API[Logger API / macros]
    Filter[Level and backtrace filtering]
    Message[LogMsg]
    Sync[Synchronous sinkIt]
    Async[AsyncLogger enqueue]
    Worker[AsyncLogThreadPool]
    Formatter[Formatter]
    Sinks[Sinks]
    Registry[Registry]
    Output[Console / file / callback]

    API --> Filter --> Message
    Message --> Sync --> Sinks
    Message --> Async --> Worker --> Sinks
    Sinks --> Formatter --> Output
    Registry -.manages default logger, configuration and worker.-> API
    Registry -.registration and lookup.-> Sinks
```

Logger separates producing a log message from writing output. `Logger` handles level checks, fmt
formatting, the flush level and backtrace; `LogMsg` carries the structured message and source location;
`Sink` handles the thread-safety policy, the Formatter and the final I/O. A logger can own several sinks,
and each sink filters and writes independently.

### Component responsibilities and data flow

- A synchronous logger creates the `LogMsg`, filters by sink, formats and writes, all on the calling thread.
- `AsyncLogger` only filters and packages the message on the calling thread, then posts an `AsyncLogMsg` to the bounded `AsyncLogThreadPool`.
- An asynchronous worker takes messages from the queue and calls the logger's backend sink and flush in the background. Queue overflow is handled by the block, discard or overrun policy.
- Several workers can consume in parallel; thread safety comes from `Mt` sinks. Asynchronous mode does not guarantee a global order of messages.

### Concurrency, lifecycle and failure handling

`Registry` holds shared pointers to named loggers, the default logger, the global level/Formatter, the
error handler and the asynchronous worker. Loggers created by a Factory can be registered automatically,
and loggers and sinks are managed through `shared_ptr`. A message in the asynchronous queue extends the
lifetime of its logger, so the logger cannot be destroyed while a worker is processing the message.

`Registry::shutdown()` stops and drains the asynchronous worker managed by the Registry, flushes the logs
and then resets the global state. The application should finish shutdown before the related sinks, files
and process resources are destroyed. If it manages an asynchronous worker directly, the worker's lifetime
must also cover every logger.

### Dependency boundaries

Logger depends on `NovaInfra::Core`, the threads library and `fmt::fmt` (linked PUBLIC). Formatters, sinks
and file event callbacks are the extension points. Logger does not depend on ThreadPool, EventBus or
Config. An application can connect other modules from a log callback, but must not use the Logger's
background worker as a general-purpose task executor.

## Build and test

### Build inside the NovaInfra repository

```bash
cmake --preset linux-ninja-debug
cmake --build --preset build-linux-ninja-debug -j2
```

Logger examples are built by default through `NOVAINFRA_LOGGER_BUILD_EXAMPLES=ON`, and the executables are
placed in `build/linux-ninja-debug/modules/logger/`.

### Use in an external CMake project

Build and install NovaInfra first:

```bash
cmake --preset linux-ninja-release
cmake --build --preset build-linux-ninja-release -j2
cmake --install build/linux-ninja-release
```

The application links Logger through the CMake package:

```cmake
find_package(NovaInfra 0.3 CONFIG REQUIRED COMPONENTS Logger)

add_executable(my_app main.cpp)
target_link_libraries(my_app PRIVATE NovaInfra::Logger)
```

If NovaInfra is installed outside the system directories, add the install prefix to `CMAKE_PREFIX_PATH`.
The repository presets install into `install/<preset>` by default.

Including the aggregate header is recommended:

```cpp
#include <novainfra/logger/log.h>
```

`NovaInfra::Logger` links `fmt::fmt` PUBLIC (a compiled library; header-only mode is no longer forced) and
propagates the required include path and threads library. If NovaInfra found an installed fmt (>= 10) when
it was built, the same fmt must also be found on the consumer's `CMAKE_PREFIX_PATH`; if NovaInfra
downloaded fmt itself, that fmt is installed alongside NovaInfra. Projects that already use fmt or spdlog
can share the same fmt. The installed package checks that its fmt major version matches the Logger build.
If your project already defines `fmt::fmt`, provide the target's `VERSION` property or `fmt_VERSION`.
Calling `find_package(fmt CONFIG REQUIRED)` first with the matching installation supplies this information.

## Quick start

```cpp
#include <novainfra/logger/log.h>

int main()
{
    auto logger = novainfra::log::factories::createConsoleLoggerMt("app");
    logger->setLevel(novainfra::log::Level::Info);

    logger->info("server started on port {}", 8080);
    logger->warn("connection count is {}", 42);
    logger->flush();
}
```

`createConsoleLoggerMt()` creates a thread-safe synchronous console logger. Loggers created by a Factory
are initialized by the Registry and registered automatically by default; if a logger with the same name
already exists, a configuration error is reported.

A directly constructed `Logger` has the default level `Level::Trace`. When a Factory creates the logger,
the Registry applies the current global configuration; the Registry's initial global level is `Level::Info`.

## Log levels, formatting and flush

### Log levels

Log levels from lowest to highest:

| Level | Purpose |
|---|---|
| `Trace` | Most detailed diagnostics |
| `Debug` | Debugging information |
| `Info` | Normal operation |
| `Warn` | Recoverable situations or ones that need attention |
| `Error` | The current operation failed |
| `Critical` | Severe failure |
| `Off` | Disables normal log output |

The enumerators are PascalCase so that they do not collide with the `DEBUG` and `ERROR` macros that build
systems and platform headers often define. The 0.1 all-caps spellings (`Level::INFO` and so on) are kept
for one release as deprecated aliases, and using them produces a deprecation warning. If a macro with the
same name is already defined, the corresponding alias is not declared. Define
`NOVAINFRA_LOG_NO_DEPRECATED_LEVELS` to drop all aliases early.

A message must pass both the logger's and the sink's level threshold:

```cpp
logger->setLevel(novainfra::log::Level::Info);
logger->sinks().front()->setLevel(novainfra::log::Level::Warn);
```

Here the logger accepts `Info` and above, but that sink only writes `Warn` and above.

### fmt-style formatting

When extra arguments are passed, the logging calls use an fmt-style `{}` format string:

```cpp
logger->info("request {} completed in {:.2f} ms", requestId, elapsedMs);
```

When only a single string argument is passed, it is treated as a plain message and braces in it do not
trigger formatting. Use `fmt::runtime()` for format strings built at run time.

### Flush

Flush all sinks explicitly:

```cpp
logger->flush();
```

Or set an automatic flush level:

```cpp
logger->setFlushLevel(novainfra::log::Level::Error);
```

For a synchronous logger, `flush()` returns after every sink has flushed. Asynchronous loggers behave
differently; see "Asynchronous logging".

## Sinks and factories

### Built-in sinks

| Sink | Factory | Description |
|---|---|---|
| `ConsoleOutSinkMt/St` | `createConsoleLoggerMt/St()` | `Trace` to `Info` go to stdout, `Warn` and above go to stderr |
| `BasicFileSinkMt/St` | `createBasicFileLoggerMt/St()` | Plain file; appends by default, can truncate |
| `RotatingFileSinkMt/St` | `createRotatingFileLoggerMt/St()` | Rotates before the file reaches its size limit and keeps history files |
| `CallbackSinkMt/St` | `Logger`/`AsyncLogger` | Passes the raw `LogMsg` to a user callback without producing formatted text |

The `Mt` variants synchronize internally and suit direct calls from several threads, as well as
asynchronous loggers with several workers. The `St` variants have no internal lock and are only for cases
where the caller already serializes access.

The callback signature of the callback sink is `void(const novainfra::log::LogMsg &)`, and it behaves like
the spdlog callback sink: the callback receives the raw structured message, and the sink does not produce a
string from the Formatter. The `message`, `loggerName` and source location in the callback argument are
`string_view` values that are valid only for the duration of the current callback; copy them if they must be
kept for later. An empty callback throws `std::invalid_argument` at construction.

```cpp
std::vector<std::string> messages;
auto callback = std::make_shared<novainfra::log::sinks::CallbackSinkMt>(
    [&messages](const novainfra::log::LogMsg &msg) {
        messages.emplace_back(msg.message.data(), msg.message.size());
    });
auto logger = std::make_shared<novainfra::log::Logger>(
    "callback", novainfra::log::sinks::SinkInitList{callback});
logger->info("message from callback sink");
```

`CallbackSinkMt` can be used with a multi-worker AsyncLogger; `CallbackSinkSt` only on the synchronous path
or a single-worker asynchronous path. Standard exceptions thrown by the callback go to the logger's error
handler; unknown exceptions are still rethrown the way Logger has always done. The callback should not
re-enter the same logger or sink, and should not block for an unbounded time.

### Plain file

```cpp
auto logger = novainfra::log::factories::createBasicFileLoggerMt(
    "file", "/tmp/application.log", false);
logger->info("append to the log file");
```

The third argument is `truncate`. The default `false` appends; `true` truncates the file when it is opened.
Missing parent directories are created automatically.

### Rotating file

```cpp
auto logger = novainfra::log::factories::createRotatingFileLoggerMt(
    "rotating", "/tmp/application.log", 10 * 1024 * 1024, 3);
```

The arguments are the logger name, the file name, the maximum size of one file in bytes and the number of
history files. For `/tmp/application.log`, history files are named `application.1.log`,
`application.2.log` and so on. The optional `rotateOnOpen=true` rotates immediately when an existing
non-empty file is opened.

The current file stays open during rotation: history files are renamed first, then the new file is opened,
and the old file is closed only after that succeeds. If any step fails (disk full, permissions, the file is
held by another process), the current message is still written to the open file, the error is reported once
through the logger's error handler, and rotation is retried with backoff (starting at 250 ms, doubling each
time, up to 30 s). During the backoff, rotation is not attempted for every message. Rotation never sleeps
while holding the sink lock. `rotateNow()` skips the backoff and tries immediately; on failure it throws,
and the file remains usable.

### Several sinks on one logger

```cpp
auto console = std::make_shared<novainfra::log::sinks::ConsoleOutSinkMt>();
auto file = std::make_shared<novainfra::log::sinks::BasicFileSinkMt>(
    "/tmp/application.log");

auto logger = std::make_shared<novainfra::log::Logger>(
    "app", novainfra::log::sinks::SinkInitList{console, file});
```

A directly constructed logger is not added to the Registry. For global management, call
`registerLogger()`, `registerOrReplaceLogger()` or `setDefaultLogger()`.

## Output pattern

Each sink owns its own Formatter. You can set a pattern on a sink directly:

```cpp
logger->sinks().front()->setPattern(
    "[%Y-%m-%d %H:%M:%S.%e] [%l] [%n] %v");
```

You can also set a Formatter for all of a logger's sinks. The logger clones the Formatter for each sink:

```cpp
logger->setFormatter(
    std::make_unique<novainfra::log::formatters::PatternFormatter>("[%l] %v"));
```

The default pattern is `%+`, which prints the time, level, logger name, thread ID, optional source location
and message. Patterns use local time by default; for UTC, construct the Formatter explicitly:

```cpp
using novainfra::log::formatters::PatternFormatter;
using novainfra::log::formatters::PatternTimeType;

logger->setFormatter(std::make_unique<PatternFormatter>(
    "%Y-%m-%d %H:%M:%S [%l] %v", PatternTimeType::UTC));
```

### Message and process fields

| Flag | Content |
|---|---|
| `%+` | Default full format |
| `%v` | Message text |
| `%n` | Logger name |
| `%l` | Level name |
| `%t` | Numeric thread ID |
| `%P` | Process ID |
| `%%` | Literal `%` |

### Source location fields

| Flag | Content |
|---|---|
| `%@` | File path and line number |
| `%s` | Short file name |
| `%g` | Full file path |
| `%#` | Line number |
| `%!` | Function name |

Source location fields have content only when a logger macro is used or a `SourceLocation` is passed explicitly.

### Time fields

| Flag | Content |
|---|---|
| `%a` / `%A` | Abbreviated / full weekday name |
| `%b` / `%h` / `%B` | Abbreviated month name / full month name |
| `%c` | Date and time |
| `%C` / `%Y` | Two-digit year / four-digit year |
| `%D` / `%x` | `MM/DD/YY` |
| `%m` / `%d` | Month / day |
| `%H` / `%I` | Hour in 24-hour / 12-hour clock |
| `%M` / `%S` | Minute / second |
| `%e` / `%f` / `%F` | Milliseconds / microseconds / nanoseconds |
| `%E` | Unix timestamp in seconds |
| `%p` | AM or PM |
| `%r` | 12-hour clock time |
| `%R` | `HH:MM` |
| `%T` / `%X` | `HH:MM:SS` |

### Elapsed time since the previous message

| Flag | Content |
|---|---|
| `%u` | Nanoseconds since the previous message |
| `%i` | Microseconds since the previous message |
| `%o` | Milliseconds since the previous message |
| `%O` | Seconds since the previous message |

Each elapsed-time flag keeps its own state, and its first output is `0`. Unsupported flags, or a pattern
that ends with a lone `%`, are rejected.

## Logging macros

Explicit logger macros use the logger passed to them:

```cpp
NOVAINFRA_LOGGER_INFO(logger, "request {} accepted", requestId);
NOVAINFRA_LOGGER_ERROR(logger, "request {} failed", requestId);
```

Global macros use the current default logger:

```cpp
NOVAINFRA_LOG_INFO("service started");
NOVAINFRA_LOG_WARN("queue is nearly full: {}", queueSize);
```

The macros record `__FILE__`, `__LINE__` and the function name. A plain `logger->info()` member call does
not record the call site.

Global macros and global functions such as `novainfra::log::info()` first check a global atomic level gate
(the default logger's level, or `Trace` when backtrace is enabled). A filtered call costs one relaxed atomic
load, does not touch the Registry, and the macro does not evaluate its arguments. The explicit logger
macros `NOVAINFRA_LOGGER_*` always evaluate their arguments.

A compile definition can prune low-level macros, and the arguments of pruned macros are not evaluated:

```cmake
target_compile_definitions(my_app PRIVATE
    NOVAINFRA_LOG_ACTIVE_LEVEL=NOVAINFRA_LOG_LEVEL_INFO
)
```

To disable source locations in macros:

```cmake
target_compile_definitions(my_app PRIVATE NOVAINFRA_LOG_NO_SOURCE_LOC)
```

## Registry and the default logger

The Registry always provides a default logger. The initial default logger has an empty name, uses a
thread-safe console sink, and has level `Info` and flush level `Off`.

By default, a Factory registers each new logger and applies the current global level, per-name level
overrides, pattern, flush level, error handler and backtrace settings.

```cpp
const auto globalLevel = novainfra::log::Level::Info;
novainfra::log::Registry::LogLevels levels{
    {"diagnostics", novainfra::log::Level::Trace},
};

novainfra::log::setLevels(std::move(levels), &globalLevel);
novainfra::log::setPattern("[%l] [%n] %v");

auto application = novainfra::log::factories::createConsoleLoggerMt("application");
auto diagnostics = novainfra::log::factories::createConsoleLoggerMt("diagnostics");
novainfra::log::setDefaultLogger(application);

NOVAINFRA_LOG_INFO("uses the application logger");
diagnostics->trace("name-specific level override");
```

Common Registry functions:

- `defaultLogger()`: get a `shared_ptr` snapshot of the current default logger
- `setDefaultLogger()`: set and register the default logger
- `findLogger()`: look up a logger by name
- `registerLogger()`: register a new name; fails if the name exists
- `registerOrReplaceLogger()`: register a logger or replace the one with the same name
- `setLevel()` / `setLevels()`: set the global level or per-name level overrides
- `setPattern()` / `setFormatter()`: update the format of current and future loggers
- `setFlushLevel()` / `setErrHandler()`: update the global flush level and error handler
- `applyAll()` / `flushAll()`: run an operation on a snapshot of the current loggers
- `dropLogger()` / `dropAll()`: remove named loggers; the default logger cannot be removed
- `setAutoRegistration()`: control whether factories register loggers automatically
- `shutdown()`: release the Registry worker, clear named loggers and global configuration, and install a new default logger

`defaultLogger()` returns a `shared_ptr` that owns the logger independently, so replacing the default
logger concurrently does not invalidate a snapshot already obtained. The global logging entry points obtain
a fresh snapshot on every call, so concurrent replacement is safe. In performance-sensitive code that can
keep using the same logger for the duration of a loop, cache the snapshot outside the loop:

```cpp
const auto logger = novainfra::log::defaultLogger();
for (const auto &item : items) {
    logger->info("processing {}", item.id);
}
```

A cached snapshot does not switch to a default logger set during the loop.

Registry configuration and registration writes run synchronously and in order. When `setLevel()`,
`setFormatter()`, `setErrHandler()`, backtrace configuration, or registering or replacing a logger returns,
every affected logger that existed before the operation started has received the new configuration. The
Registry never calls sink, Formatter, flush or logger destructor code while holding its internal state
lock, so custom components can query the Registry; the calling thread still pays for these operations
synchronously. Loggers, global Formatters and error handlers that the Registry removes or replaces are
destroyed after the state lock and the update lock are released, so their destructors can call Registry
write functions.

The Registry does not guarantee that several properties of one logger switch atomically. Calling a
logger's own configuration functions directly is not ordered with Registry updates either.

## Asynchronous logging

### Create the worker and an asynchronous logger

The Registry worker must be configured before an asynchronous Factory is used.
`initAsyncLogThreadPool()` may be called only once: a second call throws `std::logic_error`, because
replacing the worker would leave existing AsyncLoggers bound to the old, stopped worker. To reinitialize,
call `novainfra::log::shutdown()` first.

```cpp
#include <novainfra/logger/log.h>

int main()
{
    novainfra::log::async::initAsyncLogThreadPool(8192, 1);

    auto logger = novainfra::log::factories::createConsoleLoggerMt<
        novainfra::log::factories::AsyncFactory>("async-app");

    logger->info("request {} accepted", 17);
    novainfra::log::shutdown();
}
```

The first argument of `AsyncLogThreadPool` is the queue capacity, which must be greater than 0; the second
is the number of workers, from 1 to 1000. An asynchronous logger must be managed by `shared_ptr`, which the
Factory already ensures.

A queued message owns its message text and dynamic source location, so the caller's temporary strings can
be released as soon as the logging call returns.

### Queue overflow policy

| Factory | Policy | Behaviour when the queue is full |
|---|---|---|
| `AsyncFactory` | `BLOCK` | The calling thread waits for a free slot; normal log messages are not lost |
| `AsyncOverrunOldestFactory` | `OVER_RUN_OLDEST` | Overwrites the oldest normal log message |
| `AsyncDiscardNewFactory` | `DISCARD_NEW` | Discards the new log message |

The overflow policy applies only to normal log messages; control messages such as flush, configuration and
termination are never dropped because of it. Dropped messages can be inspected through the worker's
`overrunCounter()`, `discardCounter()` and the matching reset functions.

When code running on a worker thread (for example in a sink or file event callback) logs through a logger
that uses the same worker, the call never blocks, whatever the policy: if the queue is full, the message is
dropped and counted in `discardCounter()`. Blocking here would make the worker wait for itself and deadlock.

### Change the format and sinks of an asynchronous logger

`asyncLogger->setFormatter()` / `setPattern()` do not modify the sinks directly. They are queued as control
messages and applied by the worker after the messages queued before them, and the call returns
immediately. Messages logged before the call keep the old format and later messages use the new one, and no
other thread modifies a sink while the worker is writing to it. For other sink configuration (sink level,
`setPattern`, rotating file limits and so on), use `configureSinks()`, which also runs in order on the
worker thread:

```cpp
asyncLogger->configureSinks([](const std::vector<novainfra::log::sinks::SinkPtr> &sinks) {
    sinks.front()->setLevel(novainfra::log::Level::Warn);
});
```

Do not call methods of an AsyncLogger's sinks directly from other threads; with an `St` sink that is a data
race. Registry global configuration such as `novainfra::log::setPattern()` also reaches asynchronous
loggers through control messages. If `setFormatter()` / `configureSinks()` is called while the worker pool is
shutting down (after the last `shared_ptr<AsyncLogThreadPool>` is released but before worker threads finish
joining), the update is skipped and reported to the logger's error handler instead of racing with the active
worker. Strict ordering between control messages and log messages requires a single worker.

### Worker count and sink safety

Several workers may process the same logger at the same time, so every sink must return
`isThreadSafe() == true`. The built-in `Mt` sinks meet this requirement; `St` sinks are rejected when the
asynchronous logger is constructed.

A single worker can be used with `St` sinks: even with several producer threads, only that one worker
accesses the sink, serially. In that case, do not bypass the AsyncLogger and call the same sink from other
threads.

Multi-worker mode does not guarantee the final write order of messages. Use one worker when strict
ordering is required.

### Flush and shutdown

An asynchronous `logger->flush()` only guarantees that the flush control message is queued; it does not
wait for the background flush to finish. To make sure the queue is drained before exit, stop logging first
and then destroy the worker.

`novainfra::log::shutdown()` releases the worker held by the Registry. If that was the last `shared_ptr`,
the worker's destructor processes the queued messages, stops and joins the threads, and finally flushes
the asynchronous loggers that are still alive.

If the application still holds a `shared_ptr` to the worker, the worker is not destroyed right after
`shutdown()`. The application should release its own worker reference after stopping the producers, and
let the worker's destructor drain and join. Do not destroy a worker from its own callback or worker thread.

## Backtrace

Backtrace keeps the most recent messages to add context after an error occurs:

```cpp
logger->enableBacktrace(16);
logger->setLevel(novainfra::log::Level::Warn);

logger->debug("request id {}", requestId);
logger->info("preparing operation");
logger->error("operation failed");

logger->dumpBacktrace();
```

With backtrace enabled, messages below the logger's current level also enter the buffer but are not written
immediately. `dumpBacktrace()` replays the messages in buffer order, clears the buffer and flushes.
`disableBacktrace()` stops collecting; `enableBacktrace(0)` disables and clears the buffer, and enabling it
again with a positive capacity also creates a new, empty buffer.

For a synchronous logger, `dumpBacktrace()` returns after the synchronous sinks have flushed. An
AsyncLogger only queues the replayed messages and the flush request, so returning does not mean they have
reached the disk; to confirm completion, use the worker's drain/shutdown sequence.

The Registry also provides `enableBacktrace()`, `disableBacktrace()` and a `dumpBacktrace()` that acts on
the current default logger.

## File events and error handling

### File lifecycle callbacks

`FileEventHandlers` supports callbacks before and after opening and closing:

```cpp
novainfra::log::sinks::FileEventHandlers handlers;
handlers.beforeOpen = [](const novainfra::Filename &filename) {
    std::cout << "opening " << filename << '\n';
};
handlers.afterClose = [](const novainfra::Filename &filename) {
    std::cout << "closed " << filename << '\n';
};

auto logger = novainfra::log::factories::createBasicFileLoggerMt(
    "file", "/tmp/application.log", false, handlers);
```

The full set of callbacks is `beforeOpen`, `afterOpen`, `beforeClose` and `afterClose`. The callbacks run
on the file operation path; they should not re-enter the same sink or block for a long time.

### Error handler

```cpp
logger->setErrHandler([](const std::string &message) {
    std::fprintf(stderr, "logger error: %s\n", message.c_str());
});
```

The logger passes standard exceptions from the write, format and flush paths to the error handler. The
error handler should not throw; an exception it throws is contained and reported to stderr. Without an
error handler, the logger reports to stderr with throttling.

The global `novainfra::log::setErrHandler()` updates the loggers registered now and those initialized
through the Registry later.

## Custom sinks and formatters

A custom sink can derive from `BaseSink<Mutex>` and implement `_log()` and `_flush()`:

```cpp
class MemorySink final : public novainfra::log::sinks::BaseSink<std::mutex>
{
private:
    void _log(const novainfra::log::LogMsg &msg) override
    {
        records_.push_back(formatMessage(msg));
    }

    void _flush() override {}

    std::vector<std::string> records_;
};
```

`BaseSink<std::mutex>` provides thread synchronization and `isThreadSafe()` automatically. A custom sink
that implements `ISink` directly may override `isThreadSafe()` to return `true` only if `log()`, `flush()`
and its configuration accessors all support concurrent calls.

The string views in `LogMsg` are guaranteed valid only during the current `ISink::log()` call. A sink that
keeps messages must copy the relevant fields before returning.

A custom Formatter derives from `IFormatter` and implements:

```cpp
void format(const novainfra::log::LogMsg &msg, std::string &dst) override;
std::unique_ptr<novainfra::log::formatters::IFormatter> clone() const override;
```

`clone()` must return an independent Formatter, because each sink holds its own Formatter instance.

## Thread safety and lifecycle checklist

- A synchronous logger can be called from several threads, but shared sinks must be the `Mt` variant or be synchronized by the caller.
- The logger level, flush level, sink levels and error handler support concurrent reads and updates.
- A logger's sink list should not be modified in place after construction; create a new logger for a different combination.
- `St` sinks are only for a single execution context or a single-worker asynchronous path.
- An AsyncLogger must be managed by `shared_ptr`, and the worker's lifetime must cover every log submission.
- Multiple workers require thread-safe sinks and do not guarantee message order.
- An asynchronous flush is not a completion barrier when the call returns; drain and destroy the worker before exit.
- File sinks do not coordinate writes from several processes.
- File event callbacks must not re-enter the same sink.
- The Registry's default logger cannot be removed; `shutdown()` installs a new default logger.
- After the Registry singleton is destroyed during static destruction, static objects destroyed later can
  still call the logging macros, global logging functions,
  `defaultLogger()` and `flushAll()`: log messages are silently dropped, `defaultLogger()` returns a logger
  without sinks, and no destroyed object is accessed.
- To change the format or sinks of an asynchronous logger, use `setFormatter()` / `configureSinks()`; do not operate on the sinks directly from other threads.

### fork and child processes

- `fork()` followed immediately by `exec()` (including `posix_spawn`, `system()` and `popen()`) is
  supported. By default `NOVAINFRA_PREVENT_CHILD_FD=ON`, so log files are opened with `O_CLOEXEC`; after
  exec the child does not inherit the log file descriptors and cannot keep a log file open after the parent
  rotates it.
- Continuing to use the logger in a child after `fork()` without `exec()` is **not supported**: the child
  copies only the thread that called `fork()`, so the asynchronous worker threads do not exist and mutexes
  that were held may never be released. For multi-process logging, create a new logger and sinks in the
  child (and do not use the inherited asynchronous worker), or start the child through exec.
- Set `NOVAINFRA_PREVENT_CHILD_FD=OFF` to restore inheritable descriptors; this option changes the ABI tag (`_inheritfd`).

## Example index

| Example | Content |
|---|---|
| [`logger_example.cpp`](../modules/logger/examples/core/logger_example.cpp) | Synchronous console and file, multiple sinks, macros and fmt arguments |
| [`backtrace_example.cpp`](../modules/logger/examples/core/backtrace_example.cpp) | Backtrace buffering and replay |
| [`registry_example.cpp`](../modules/logger/examples/core/registry_example.cpp) | Global configuration, default and named loggers |
| [`async_logger_example.cpp`](../modules/logger/examples/async/async_logger_example.cpp) | Asynchronous console and file loggers |
| [`async_st_logger_example.cpp`](../modules/logger/examples/async/async_st_logger_example.cpp) | Multiple producers with a single worker and an `St` sink |
| [`async_overflow_example.cpp`](../modules/logger/examples/async/async_overflow_example.cpp) | The three queue overflow policies and their counters |
| [`rotating_file_sink_example.cpp`](../modules/logger/examples/sinks/rotating_file_sink_example.cpp) | File rotation and history files |
| [`file_events_example.cpp`](../modules/logger/examples/sinks/file_events_example.cpp) | File callbacks and I/O error handling |
| [`custom_sink_formatter_example.cpp`](../modules/logger/examples/extensions/custom_sink_formatter_example.cpp) | Custom sink and Formatter |

### Benchmark timing

In the throughput scenarios, `batch-mean p95` is a percentile of per-batch averages. The per-message
asynchronous scenario measures P50/P95/P99 latency from just before enqueueing to the sink, which includes
formatting, queueing and the sink's index lookup, and also reports the peak RSS of the process. Backtrace
buffers own their source strings and copy them when moving messages to the asynchronous queue; direct calls
to the logging macros keep the optimization of using static source strings.
