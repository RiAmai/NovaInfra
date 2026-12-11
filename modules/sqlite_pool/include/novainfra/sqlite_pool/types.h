#pragma once

#include <novainfra/core/namespace.h>
#include <novainfra/core/types.h>
#include "sqlite3.h"

#include <unordered_map>
#include <string>
#include <vector>
#include <functional>

NOVAINFRA_NAMESPACE_BEGIN
namespace sqlitepool {

using Row = std::unordered_map<std::string, std::string>;
using RowSet = std::vector<Row>;

// Receives errors that cannot be thrown to a caller: a write connection
// released with an open transaction, a failed background checkpoint or health
// check, a journal mode that did not take effect. Called on the releasing or
// maintenance thread; must not throw and must not acquire pool connections.
using PoolErrorHandler = std::function<void(int /*sqlite code*/, const std::string & /*message*/)>;

struct PoolOptions {
    Uint32 readConnections = 0;  // Number of read-only connections (0 = max(hardware_concurrency, 4))
    int pageCacheSize = -8000;   // SQLite page cache (negative = KiB; e.g. -8000 -> 8MB)
    int busyTimeoutMs = 5000;    // Busy-wait timeout in ms
    Uint32 healthCheckIntervalMs = 30000;  // Background health check interval (0 = disabled)
    std::string journalMode = "WAL";       // Journal mode (WAL strongly recommended)
    int walAutoCheckpointPages = 1000;     // PRAGMA wal_autocheckpoint on the writer (0 = disabled)
    // PRAGMA journal_size_limit on the writer: after a checkpoint resets the
    // WAL, the file is truncated to this many bytes (-1 = never truncate).
    Int64 journalSizeLimit = 64 * 1024 * 1024;
    // Background PASSIVE checkpoint interval (0 = disabled). Skipped when the
    // writer is busy; never waits for readers.
    Uint32 checkpointIntervalMs = 0;
    // SQLCipher passphrase applied to every connection before anything else.
    // Requires a SQLCipher build; the pool refuses to open otherwise (and when
    // PRAGMA cipher_version reports that the linked library is not SQLCipher).
    std::string encryptionKey;
    std::vector<std::string> pragmas;  // Extra PRAGMAs applied to every connection, e.g. "foreign_key=ON"
    // Post-open hook (after the key, before busy timeout and PRAGMAs).
    std::function<void(sqlite3 *, bool /*is_write*/)> onPostOpen = nullptr;
    PoolErrorHandler onError = nullptr;  // nullptr = write to stderr
};

struct HealthCheckResult {
    Size checked{0};
    Size healthy{0};
    Size replaced{0};
    Size failed{0};
    Size skippedBusy{0};
};

enum class TransactionMode {
    Deferred,   // BEGIN DEFERRED: take the write lock on the first write
    Immediate,  // BEGIN IMMEDIATE: take the write lock at BEGIN (default)
    Exclusive,  // BEGIN EXCLUSIVE
};

struct CheckpointResult {
    // SQLITE_OK, or SQLITE_BUSY when the writer or the checkpoint could not
    // finish before the timeout. Other errors are thrown as SqliteError.
    int rc{SQLITE_OK};
    int walFrames{-1};          // Frames in the WAL (-1 if unknown / not WAL)
    int checkpointedFrames{-1};  // Frames copied back to the database (-1 if unknown)

    bool ok() const noexcept { return rc == SQLITE_OK; }
    bool busy() const noexcept { return rc == SQLITE_BUSY; }
};

}  // namespace sqlitepool
NOVAINFRA_NAMESPACE_END
