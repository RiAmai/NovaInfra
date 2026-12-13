#pragma once

#include <novainfra/sqlite_pool/export.h>

#include <novainfra/sqlite_pool/types.h>
#include <novainfra/sqlite_pool/statement.h>
#include <novainfra/sqlite_pool/write_conn.h>
#include <novainfra/sqlite_pool/read_conn.h>
#include <novainfra/sqlite_pool/transaction.h>

#include <novainfra/core/macros.h>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>


NOVAINFRA_NAMESPACE_BEGIN
namespace sqlitepool {

struct PoolState;

class NOVAINFRA_SQLITE_POOL_API ConnectionPool
{
public:
    explicit ConnectionPool(const std::string &path, PoolOptions config = {});
    ~ConnectionPool();
    NOVAINFRA_DISABLE_COPY_MOVE(ConnectionPool)

    // Acquire the exclusive write handle, waiting while another lease holds it.
    // Throws SqliteError(SQLITE_MISUSE) if the calling thread acquired the
    // writer and has not released it yet (WriteConn, Statement or Transaction
    // still alive): waiting would deadlock. Ownership is tracked per acquiring
    // thread, so this also applies after handing the WriteConn to another thread.
    WriteConn write();
    // Same, but give up after `timeout` (std::nullopt).
    std::optional<WriteConn> write(std::chrono::milliseconds timeout);
    // Same, but never wait.
    std::optional<WriteConn> tryWrite();

    // Acquire a free read handle, waiting until a slot becomes available.
    ReadConn read();
    std::optional<ReadConn> read(std::chrono::milliseconds timeout);
    std::optional<ReadConn> tryRead();

    Size readPoolSize() const NOVAINFRA_NOEXCEPT;
    const std::string &path() const NOVAINFRA_NOEXCEPT { return path_; }

    // PRAGMA integrity_check - throws on failure
    void integrityCheck();
    // PRAGMA optimize (acquires the writer)
    void optimize();

    // WAL checkpoint on the write connection. Does not wait for read slots.
    // PASSIVE copies what it can without waiting for readers. FULL, RESTART and
    // TRUNCATE wait for readers through SQLite's busy handler. Waiting for the
    // writer and for readers together is bounded by `timeout` (default:
    // PoolOptions::busyTimeoutMs); on expiry the result is SQLITE_BUSY.
    // Other SQLite errors are thrown.
    CheckpointResult checkpoint(int mode = SQLITE_CHECKPOINT_PASSIVE);
    CheckpointResult checkpoint(int mode, std::chrono::milliseconds timeout);

    // Check idle connections and replace unhealthy handles.
    HealthCheckResult checkHealth();
    // Return the most recent manual or background health-check result.
    HealthCheckResult lastHealthCheck() const;
    // Sum of all health-check results since the pool was created.
    HealthCheckResult healthCheckTotals() const;

private:
    sqlite3 *openDb(bool readonly);
    void applyConfig(sqlite3 *db, bool isWriter);
    void execPragma(sqlite3 *db, const std::string &sql);
    bool probe(sqlite3 *db) const;
    void maintenanceLoop();
    void stopMaintenanceThread() NOVAINFRA_NOEXCEPT;

    std::string path_;
    PoolOptions config_;
    std::shared_ptr<PoolState> state_;
    std::thread maintenanceThread_;
    std::mutex healthRunMtx_;
    mutable std::mutex healthMtx_;
    std::condition_variable healthCv_;
    bool healthStop_{false};
    HealthCheckResult lastHealthResult_{};
    HealthCheckResult healthTotals_{};
};

}  // namespace sqlitepool
NOVAINFRA_NAMESPACE_END
