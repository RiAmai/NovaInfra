# NovaInfra SqlitePool Module

**English** | [简体中文](sqlite_pool.zh-CN.md)

`NovaInfra::SqlitePool` is a thread-safe connection pool for SQLite. It always uses one exclusive writer and several read-only readers, which suits applications that read much more than they write and need clear transaction boundaries. Connections and prepared statements are managed with RAII.

## Module architecture

```mermaid
flowchart LR
    App[Application threads]
    Pool[ConnectionPool]
    Writer[Exclusive WriteConn]
    Readers[ReadConn slots]
    Lease[RAII lease]
    Statement[Statement]
    SQLite[SQLite / SQLCipher backend]
    Health[Health check thread]

    App --> Pool
    Pool --> Writer
    Pool --> Readers
    Writer --> Lease
    Readers --> Lease
    Lease --> Statement
    Writer --> SQLite
    Readers --> SQLite
    Health -->|SELECT 1, replace failed connections| Pool
```

### Components and data flow

- `ConnectionPool` creates the database handles, applies the PRAGMA and post-open configuration, and coordinates one writer and several reader slots.
- `WriteConn` holds the only write connection and runs write SQL, transactions, commits and rollbacks. `ReadConn` takes a read-only connection from an idle slot.
- `Statement` wraps a prepared statement, parameter binding and row-by-row reading. It keeps the underlying connection alive through a shared lease.
- The SQLite backend can be the system SQLite, a bundled SQLite or SQLCipher. The key is set through `PoolOptions::encryptionKey`, and the pool verifies that encryption is actually in effect.
- When `PoolOptions::healthCheckIntervalMs` or `checkpointIntervalMs` is greater than zero, a background maintenance thread starts. The first replaces idle connections that fail the probe; the second runs a PASSIVE checkpoint periodically.

### Concurrency, lifecycle and failure handling

The write connection is a single-slot resource: a thread calling `write()` blocks until any other write lease is released. Read connections run concurrently, one per slot, and `read()` blocks when every slot is busy. Use `write(timeout)` / `read(timeout)` to bound the wait and `tryWrite()` /
`tryRead()` to avoid waiting. Connection objects cannot be copied, only moved, and release their lease in the destructor. Transactions run only on a WriteConn, through the
`Transaction` guard or `transaction()`.

When the last lease is released (the `WriteConn` and every `Statement` and `Transaction` created from it have been destroyed) and a transaction is still open on the connection, the pool rolls it back and reports it through `PoolOptions::onError`, so the next writer does not inherit it.

WAL, busy timeout, page cache and extra PRAGMAs are applied when a connection is created. Health checks only touch idle connections, so they never use a SQLite handle at the same time as application code holding that connection. `lastHealthCheck()` returns the result of the most recent check.

### Dependency boundaries

The `ConnectionPool` destructor stops the health check thread, waits for it to exit, and then releases the connections. The application should release every ReadConn, WriteConn
and Statement before the pool is destroyed. SqlitePool depends on `NovaInfra::Core`, the thread library and the SQLite backend. It does not depend on Logger,
ThreadPool or EventBus.

## Build and test

Enable the module and build the examples:

```bash
cmake --preset linux-ninja-debug
cmake --build --preset build-linux-ninja-debug -j2
```

Link the application against `NovaInfra::SqlitePool`:

```cmake
find_package(NovaInfra 0.3 CONFIG REQUIRED COMPONENTS SqlitePool)
target_link_libraries(my_app PRIVATE NovaInfra::SqlitePool)
```

Plain SQLite is used by default. For encryption, see "Encryption (SQLCipher)" below.

## Quick start

```cpp
#include <novainfra/sqlite_pool/connection_pool.h>

#include <iostream>
#include <string>

int main()
{
    novainfra::sqlitepool::PoolOptions config;
    config.readConnections = 2;
    config.pageCacheSize = -2048; // Up to about 2 MiB of page cache per connection, allocated on demand.
    config.pragmas.emplace_back("foreign_keys=ON");

    novainfra::sqlitepool::ConnectionPool pool("notes.db", config);

    {
        auto writer = pool.write();
        writer.exec("CREATE TABLE IF NOT EXISTS notes ("
                    "id INTEGER PRIMARY KEY, title TEXT NOT NULL)");
        writer.transaction([](novainfra::sqlitepool::WriteConn &tx) {
            auto statement = tx.prepare("INSERT INTO notes(title) VALUES(?)");
            statement.bind(1, std::string("first note")).exec();
        });
    }

    {
        auto reader = pool.read();
        for (const auto &row : reader.query("SELECT id, title FROM notes ORDER BY id")) {
            std::cout << row.at("id") << ": " << row.at("title") << '\n';
        }
    }

    pool.integrityCheck();
}
```

The complete example is in `modules/sqlite_pool/examples/sqlite_pool_example.cpp`.

## Connection model and concurrency

- `ConnectionPool::write()` acquires the only write connection. While one thread holds it, other threads wait.
- A thread that calls `write()` again while it still holds a write lease (a `WriteConn`, `Statement` or `Transaction` that has not been destroyed)
  gets `SqliteError(SQLITE_MISUSE)` instead of blocking on itself; `tryWrite()` returns empty. For example, do not call
  `pool.optimize()` inside a `transaction()` callback. The check is based on the thread that acquired the write connection: if a `WriteConn` is handed to another
  thread, the original thread gets the same error when it calls `write()` before the connection is released. In that case, wait for the task that took it over to finish before acquiring again.
- `ConnectionPool::read()` takes an idle connection from the read-only slots. When all slots are busy, the calling thread waits.
- `write(timeout)` and `read(timeout)` return `std::nullopt` on timeout; `tryWrite()` and `tryRead()` never wait.
- A write lease can be released on any thread (for example, by handing a `Statement` to another thread to destroy).
- When `readConnections == 0`, the number of connections defaults to `max(hardware_concurrency, 4)`.
- `ReadConn` and `WriteConn` are move-only and release their lease in the destructor.
- A `Statement` created from a connection keeps holding that lease, so the statement can still be used after the connection object goes out of scope.
- Do not run unrelated slow work while holding a connection; it reduces the available concurrency.

## Main API

### `ConnectionPool`

| API | Purpose |
| --- | --- |
| `write()` / `write(timeout)` / `tryWrite()` | Acquire the exclusive write connection; the last two return `std::nullopt` on timeout or when busy |
| `read()` / `read(timeout)` / `tryRead()` | Acquire a read-only connection |
| `readPoolSize()` | Return the number of read-only slots |
| `integrityCheck()` | Run `PRAGMA integrity_check`; throws on failure |
| `optimize()` | Run `PRAGMA optimize` |
| `checkpoint(mode[, timeout])` | Run a WAL checkpoint on the write connection; returns `CheckpointResult` |
| `checkHealth()` | Check idle connections and replace failed ones |
| `lastHealthCheck()` | Return the result of the most recent health check |
| `healthCheckTotals()` | Return the cumulative results of all health checks since creation |

### `ReadConn` and `WriteConn`

`ReadConn` provides `query(sql)` and `prepare(sql)`. `WriteConn` also provides `exec(sql)`, `transaction(callback)`,
`inTransaction()` and `rollback()`; `begin()` / `commit()` are deprecated.

### Transactions

```cpp
auto writer = pool.write();
novainfra::sqlitepool::Transaction tx(writer);  // BEGIN IMMEDIATE
writer.exec("UPDATE accounts SET balance = balance - 10 WHERE id = 1");
writer.exec("UPDATE accounts SET balance = balance + 10 WHERE id = 2");
tx.commit();  // Without commit(), the destructor issues ROLLBACK
```

- The default is `TransactionMode::Immediate`, which takes the database write lock at BEGIN. A deferred transaction would only fail at its first write
  if another process holds the lock. `Deferred` and `Exclusive` are also available.
- If the connection already has a transaction, a new `Transaction` uses a SAVEPOINT (the mode is ignored): `commit()` runs RELEASE,
  and rollback undoes only the changes made since that guard was opened. Guards must end in the reverse order of creation.
- `transaction(callback)` is equivalent to running the callback inside a guard and committing. If the callback throws, the transaction is rolled back and the original exception is rethrown;
  a nested call rolls back only the inner level.
- `Transaction` holds the write lease and stays valid after the original `WriteConn` is moved or destroyed.
- If `commit()` fails (for example with `SQLITE_BUSY`), the guard stays active and rolls back in its destructor. If SQLite has already rolled back on its own
  (`SQLITE_FULL`, `SQLITE_IOERR` and so on), the destructor does not report another error.

### `Statement`

Statements support positional and named parameters:

```cpp
auto statement = writer.prepare(
    "INSERT INTO notes(title, priority) VALUES(:title, :priority)");
statement.bind(":title", std::string("important"))
         .bind(":priority", 2.0)
         .exec();
```

Common operations:

- `exec()` runs a write statement and resets it.
- `query()` returns a `RowSet` that owns its data; every field is stored as a string.
- `step()` processes results one row at a time, together with `columnInt`, `columnInt64`, `columnDouble`, `columnText` and `columnNull`.
- `columnTextView()` returns a non-owning view of SQLite's internal text. The view is valid only until the next `step()`, `reset()` or the statement's destruction.

To reduce allocations while processing rows, prefer `step()` and the typed column accessors. Use `query()` when you want all results at once.

## Configuration

```cpp
novainfra::sqlitepool::PoolOptions config;
config.readConnections = 4;
config.pageCacheSize = -16000;       // Negative values are in KiB
config.busyTimeoutMs = 5000;
config.healthCheckIntervalMs = 30000;
config.journalMode = "WAL";
config.checkpointIntervalMs = 60000;
config.pragmas.emplace_back("foreign_keys=ON");
config.onError = [](int code, const std::string &message) {
    // Problems that cannot be thrown to a caller, such as background errors or rollback of a leftover transaction
};
```

| Option | Default | Description |
| --- | --- | --- |
| `readConnections` | `0` | Automatically use `max(hardware threads, 4)` read-only connections |
| `pageCacheSize` | `-8000` | SQLite page cache; negative values are in KiB |
| `busyTimeoutMs` | `5000` | SQLite busy timeout |
| `healthCheckIntervalMs` | `30000` | Background health check interval; `0` disables it |
| `journalMode` | `WAL` | Journal mode used by the writer, normally WAL; reported through `onError` if it does not take effect |
| `walAutoCheckpointPages` | `1000` | Writer `PRAGMA wal_autocheckpoint`; `0` disables automatic checkpoints |
| `journalSizeLimit` | `64 MiB` | Writer `PRAGMA journal_size_limit`; the WAL is truncated to this size after a reset; `-1` means no limit |
| `checkpointIntervalMs` | `0` | Background PASSIVE checkpoint interval; `0` disables it |
| `encryptionKey` | empty | SQLCipher key; see "Encryption" |
| `pragmas` | empty | Extra PRAGMAs applied to every new connection |
| `onPostOpen` | empty | Called after each connection opens (after the key, before the busy timeout and PRAGMAs); receives the SQLite handle and whether it is the writer |
| `onError` | empty | Receives errors that cannot be thrown to a caller; writes to stderr when empty. Must not throw and must not acquire pool connections |

In WAL mode, reads and writes can usually run in parallel. Change `journalMode` only if you understand the effects of SQLite's journal modes.

## WAL checkpoint

`checkpoint(mode, timeout)` runs on the write connection and does not need every read slot to be idle:

| Mode | Behavior |
| --- | --- |
| `SQLITE_CHECKPOINT_PASSIVE` (default) | Copies only frames not held by a reader's snapshot; does not wait for readers |
| `FULL` / `RESTART` / `TRUNCATE` | Waits for readers to finish through SQLite's busy handler |

Waiting for the write connection and waiting for readers share one timeout (default `busyTimeoutMs`). On timeout the call returns with `result.busy()` set instead of blocking
forever. Other SQLite errors throw `SqliteError`. `CheckpointResult` also reports the number of WAL frames, `walFrames`, and the number of frames written back,
`checkpointedFrames`.

Long-running read transactions (or a `Statement` that has not been read to the end) keep the WAL growing. `checkpointIntervalMs` enables background
PASSIVE checkpoints (a round is skipped while the writer is busy), and `journalSizeLimit` truncates the file after the WAL is reset.

## Encryption (SQLCipher)

Select the SQLCipher backend at configure time:

```bash
cmake -S . -B build -DNOVAINFRA_SQLITE_BACKEND=sqlcipher
# Or: make configure fail when auto cannot find SQLCipher, instead of falling back to plaintext SQLite
cmake -S . -B build -DNOVAINFRA_SQLITE_BACKEND=auto -DNOVAINFRA_SQLITE_REQUIRE_ENCRYPTION=ON
```

Then pass the key through `encryptionKey`:

```cpp
config.encryptionKey = loadKeyFromSecretStore();
```

The pool calls `sqlite3_key` right after each connection opens, then checks `PRAGMA cipher_version` and reads the schema once:

- A key set on a non-SQLCipher build: the constructor throws `SqliteError(SQLITE_MISUSE)` before the database file is created.
- The linked library is not SQLCipher (`cipher_version` is empty): the pool refuses to open.
- A wrong key: the constructor throws `SqliteError`.

Error messages never contain the key. Do not run `PRAGMA key` in `onPostOpen`: if plain SQLite is linked, it is silently ignored
and the data is written in plaintext.

## Health checks

By default the pool probes connections in the background with `SELECT 1` every 30 seconds. You can also call `checkHealth()` manually:

```cpp
auto result = pool.checkHealth();
if (result.failed != 0) {
    // Record the number of connections that could not be rebuilt
}
auto latest = pool.lastHealthCheck();
```

`HealthCheckResult` contains `checked`, `healthy`, `replaced`, `failed` and `skippedBusy`. Health checks skip readers that are in use,
and never preempt the writer while it is writing. A failed connection is closed and rebuilt with the original configuration; a slot that cannot be rebuilt is
retried in later checks. When background health checks are disabled (`healthCheckIntervalMs == 0`) and no healthy or in-use connection remains, `read()` / `write()`
throw `SqliteError(SQLITE_CANTOPEN)` immediately instead of waiting forever until a manual `checkHealth()` rebuilds the pool. `lastHealthCheck()` keeps only the most recent round, so monitoring should use the cumulative `healthCheckTotals()`. A background check that
cannot rebuild a connection also reports it through `onError`.

If you do not need background monitoring, set:

```cpp
config.healthCheckIntervalMs = 0;
```

## Errors and lifecycle

A failed SQLite operation throws `novainfra::sqlitepool::SqliteError`; `code()` returns the SQLite error code:

```cpp
try {
    auto rows = pool.read().query("SELECT ...");
} catch (const novainfra::sqlitepool::SqliteError &error) {
    std::cerr << error.code() << ": " << error.what() << '\n';
}
```

The pool destructor stops the health check thread and closes the connections. The application must keep the pool alive for as long as any thread uses it, and must not use leftover connections or statements after the pool is destroyed.

## Production recommendations

1. Use WAL and keep write transactions small.
2. Set the number of readers from your actual concurrency and query times; do not just keep increasing it.
3. Let `ReadConn`, `WriteConn` and `Statement` go out of scope as soon as possible.
4. Use `step()` for large result sets instead of building a complete `RowSet` at once.
5. Enable health checks and monitor the `failed` and `replaced` counters.
6. Call `integrityCheck()` and `optimize()` regularly in a maintenance window. Control the WAL size with `checkpointIntervalMs` or periodic
   `checkpoint()` calls, and check `CheckpointResult::busy()`.
7. Configure `onError` and connect it to logging or monitoring. A rollback of a leftover transaction means a caller forgot to commit.

## Capacity settings for long-running services

In production, set the number of readers and the per-connection cache explicitly. The default reader count is `max(hardware_concurrency, 4)`, plus one writer; the default `pageCacheSize=-8000` is in KiB. With the defaults, a 64-core machine has 65 connections and a page cache budget of about 508 MiB (allocated on demand), plus memory for statements, result sets, mmap and so on.

A health check reserves idle read slots one at a time, then runs the probe, reopens the connection and calls `onPostOpen` outside the lock, so other slots can still be borrowed or returned meanwhile. `onPostOpen` must not re-enter `checkHealth()` or wait for the slot that is reserved.

The `RowSet` returned by `query()` materializes every row and column as a string. Floating-point values are written with `max_digits10` so that a double round-trips exactly; the text may use an exponent and no longer has a fixed six decimal places. For large result sets, prefer streaming with `prepare()`, `step()` and `columnInt64/Double/TextView()`. To tell NULL from an empty string, use `columnNull()` from the typed API.

In the benchmark output, `batch-mean p95` is a percentile of per-batch average times. The per-SELECT measurement reports the P50/P95/P99 of single operations, and its timing includes the clock and result materialization overhead. Peak RSS is the highest value reached by the whole process.
