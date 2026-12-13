#include <novainfra/sqlite_pool/connection_pool.h>
#include <novainfra/sqlite_pool/sqlite_error.h>

#include "pool_state.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <limits>
#include <sstream>
#include <thread>
#include <utility>

NOVAINFRA_NAMESPACE_BEGIN
namespace sqlitepool {

namespace {
using SteadyClock = std::chrono::steady_clock;

struct ReadLease {
    explicit ReadLease(std::shared_ptr<PoolState> pool) : state(std::move(pool)) {}
    ReadLease(const ReadLease &) = delete;
    ReadLease &operator=(const ReadLease &) = delete;
    ~ReadLease()
    {
        if (!armed) {
            return;
        }
        // An explicit BEGIN on a reader pins a WAL snapshot and blocks
        // checkpoints for every later borrower.
        state->rollbackAbandoned(db, "read");
        {
            std::lock_guard<std::mutex> lock(state->slotMtx);
            if (index < state->readBusy.size()) {
                state->readBusy[index] = false;
            }
        }
        // Only read() callers wait on slotCv and each release frees one slot.
        state->slotCv.notify_one();
    }

    std::shared_ptr<PoolState> state;
    sqlite3 *db{nullptr};
    Size index{0};
    bool armed{false};
};

// Deadline helper: a timeout of milliseconds::max() means "wait forever".
struct Deadline {
    // Anything beyond ~100 years is treated as forever (avoids time_point overflow).
    explicit Deadline(std::chrono::milliseconds timeout)
        : forever(timeout >= std::chrono::hours(24 * 365 * 100)),
          at(forever ? SteadyClock::time_point::max()
                     : SteadyClock::now() + std::max(timeout, std::chrono::milliseconds::zero()))
    {
    }
    bool forever;
    SteadyClock::time_point at;

    template <typename Lock, typename Predicate>
    bool wait(std::condition_variable &cv, Lock &lock, Predicate predicate) const
    {
        if (forever) {
            cv.wait(lock, predicate);
            return true;
        }
        return cv.wait_until(lock, at, predicate);
    }

    std::chrono::milliseconds remaining() const
    {
        if (forever) {
            return std::chrono::milliseconds::max();
        }
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(at - SteadyClock::now());
        return std::max(left, std::chrono::milliseconds::zero());
    }
};

constexpr std::chrono::milliseconds kWaitForever = std::chrono::milliseconds::max();

std::string lowerCase(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

// Run a single-row, single-column query and return the text (empty if no row).
std::string queryText(sqlite3 *db, const char *sql, int *rcOut = nullptr)
{
    sqlite3_stmt *stmt = nullptr;
    int rc = sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr);
    std::string value;
    if (rc == SQLITE_OK) {
        rc = sqlite3_step(stmt);
        if (rc == SQLITE_ROW) {
            const unsigned char *text = sqlite3_column_text(stmt, 0);
            if (text) {
                value.assign(reinterpret_cast<const char *>(text),
                             static_cast<std::size_t>(sqlite3_column_bytes(stmt, 0)));
            }
            rc = SQLITE_OK;
        } else if (rc == SQLITE_DONE) {
            rc = SQLITE_OK;
        }
    }
    sqlite3_finalize(stmt);
    if (rcOut) {
        *rcOut = rc;
    }
    return value;
}
}  // namespace

ConnectionPool::ConnectionPool(const std::string &path, PoolOptions config)
    : path_(path), config_(std::move(config)), state_(std::make_shared<PoolState>())
{
    if (config_.readConnections == 0) {
        const Uint32 hw = std::thread::hardware_concurrency();
        config_.readConnections = hw > 0 ? std::max(hw, 4U) : 4U;
    }
#ifndef NOVAINFRA_SQLITE_POOL_USE_SQLCIPHER
    if (!config_.encryptionKey.empty()) {
        NOVAINFRA_THROW(SqliteError("open[" + path_ +
                                        "]: PoolOptions::encryptionKey is set but NovaInfra was built "
                                        "without SQLCipher (NOVAINFRA_SQLITE_BACKEND=sqlcipher); refusing "
                                        "to create an unencrypted database",
                                    SQLITE_MISUSE));
    }
#endif
    state_->onError = config_.onError;
    state_->autoHealthCheck = config_.healthCheckIntervalMs != 0;
    NOVAINFRA_TRY
    {
        state_->writeDb = openDb(false);
        applyConfig(state_->writeDb, true);
        state_->readDbs.reserve(config_.readConnections);
        state_->readBusy.assign(config_.readConnections, false);
        for (Uint32 i = 0; i < config_.readConnections; ++i) {
            sqlite3 *db = openDb(true);
            NOVAINFRA_TRY
            {
                applyConfig(db, false);
            }
            NOVAINFRA_CATCH_ALL_BODY({
                sqlite3_close_v2(db);
                NOVAINFRA_RETHROW_CURRENT();
            })
            state_->readDbs.push_back(db);
        }
        if (config_.healthCheckIntervalMs != 0 || config_.checkpointIntervalMs != 0) {
            maintenanceThread_ = std::thread(&ConnectionPool::maintenanceLoop, this);
        }
    }
    NOVAINFRA_CATCH_ALL_BODY({
        state_.reset();
        NOVAINFRA_RETHROW_CURRENT();
    })
}

ConnectionPool::~ConnectionPool()
{
    stopMaintenanceThread();
}

Size ConnectionPool::readPoolSize() const NOVAINFRA_NOEXCEPT
{
    return state_ ? state_->readDbs.size() : 0;
}

sqlite3 *ConnectionPool::openDb(bool readonly)
{
    const int flags = readonly ? (SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX)
                               : (SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX);
    sqlite3 *db = nullptr;
    const int rc = sqlite3_open_v2(path_.c_str(), &db, flags, nullptr);
    if (rc != SQLITE_OK) {
        const std::string msg = db ? sqlite3_errmsg(db) : sqlite3_errstr(rc);
        if (db) {
            sqlite3_close_v2(db);
        }
        NOVAINFRA_THROW(SqliteError("open[" + path_ + "]: " + msg, rc));
    }
    return db;
}

void ConnectionPool::applyConfig(sqlite3 *db, bool isWriter)
{
#ifdef NOVAINFRA_SQLITE_POOL_USE_SQLCIPHER
    if (!config_.encryptionKey.empty()) {
        const int keyRc = sqlite3_key(db, config_.encryptionKey.data(),
                                      static_cast<int>(config_.encryptionKey.size()));
        if (keyRc != SQLITE_OK) {
            NOVAINFRA_THROW(SqliteError("open[" + path_ + "]: sqlite3_key failed", keyRc));
        }
    }
#endif
    if (config_.onPostOpen) {
        config_.onPostOpen(db, isWriter);
    }
    if (!config_.encryptionKey.empty()) {
        // A library that only claims to be SQLCipher (or a plain SQLite picked
        // up at link time) ignores the key and writes plaintext.
        if (queryText(db, "PRAGMA cipher_version").empty()) {
            NOVAINFRA_THROW(SqliteError("open[" + path_ +
                                            "]: PRAGMA cipher_version is empty: the linked SQLite is not "
                                            "SQLCipher; refusing to open without encryption",
                                        SQLITE_MISUSE));
        }
        // Touch the schema so a wrong key fails here, not on the first query.
        int rc = SQLITE_OK;
        queryText(db, "SELECT count(*) FROM sqlite_master", &rc);
        if (rc != SQLITE_OK) {
            NOVAINFRA_THROW(SqliteError("open[" + path_ + "]: cannot read database with the configured key: " +
                                            sqlite3_errmsg(db),
                                        rc));
        }
    }
    if (sqlite3_busy_timeout(db, config_.busyTimeoutMs) != SQLITE_OK) {
        NOVAINFRA_THROW(SqliteError("busy_timeout"));
    }
    if (isWriter) {
        int rc = SQLITE_OK;
        const std::string mode =
            queryText(db, ("PRAGMA journal_mode=" + config_.journalMode + ";").c_str(), &rc);
        if (rc != SQLITE_OK) {
            NOVAINFRA_THROW(SqliteError("pragma [journal_mode=" + config_.journalMode + "]: " +
                                            sqlite3_errmsg(db),
                                        rc));
        }
        if (lowerCase(mode) != lowerCase(config_.journalMode)) {
            state_->report(SQLITE_WARNING, "open[" + path_ + "]: journal_mode=" + config_.journalMode +
                                          " requested but the database uses " + mode);
        }
        execPragma(db, "PRAGMA synchronous=NORMAL;");
        execPragma(db, "PRAGMA wal_autocheckpoint=" + std::to_string(config_.walAutoCheckpointPages) + ";");
        execPragma(db, "PRAGMA journal_size_limit=" + std::to_string(config_.journalSizeLimit) + ";");
    }
    execPragma(db, "PRAGMA cache_size=" + std::to_string(config_.pageCacheSize) + ";");
    execPragma(db, "PRAGMA temp_store=MEMORY;");
    execPragma(db, "PRAGMA mmap_size=268435456;");
    for (const auto &p : config_.pragmas) {
        execPragma(db, "PRAGMA " + p + ";");
    }
}

void ConnectionPool::execPragma(sqlite3 *db, const std::string &sql)
{
    char *err = nullptr;
    const int rc = sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &err);
    if (rc != SQLITE_OK) {
        const std::string msg = err ? err : sqlite3_errstr(rc);
        sqlite3_free(err);
        NOVAINFRA_THROW(SqliteError("pragma [" + sql + "]: " + msg, rc));
    }
}

namespace {
// Acquire the writer. Returns nullptr on timeout. Throws on re-entrant use when
// `wait` is set (waiting on yourself never ends).
sqlite3 *acquireWriter(PoolState &state, std::chrono::milliseconds timeout, bool wait)
{
    std::unique_lock<std::mutex> lock(state.writeMtx);
    if (state.writeBusy && state.writeOwner == std::this_thread::get_id()) {
        if (!wait) {
            return nullptr;
        }
        NOVAINFRA_THROW(SqliteError("write: this thread already holds the write connection (a WriteConn, "
                                    "Statement or Transaction from an earlier write() is still alive); "
                                    "waiting would deadlock",
                                    SQLITE_MISUSE));
    }
    const auto available = [&state] { return !state.writeBusy && state.writeDb != nullptr; };
    const auto dead = [&state] { return !state.autoHealthCheck && !state.writeBusy && state.writeDb == nullptr; };
    if (!wait) {
        if (!available()) {
            return nullptr;
        }
    } else {
        if (!Deadline(timeout).wait(state.writeCv, lock, [&] { return available() || dead(); })) {
            return nullptr;
        }
        if (dead()) {
            NOVAINFRA_THROW(SqliteError("write: no healthy write connection available", SQLITE_CANTOPEN));
        }
    }
    state.writeBusy = true;
    state.writeOwner = std::this_thread::get_id();
    return state.writeDb;
}

struct ReaderSlot {
    Size index{0};
    sqlite3 *db{nullptr};
};

// Reserve a free, healthy read slot. Returns db == nullptr on timeout.
ReaderSlot acquireReader(PoolState &state, std::chrono::milliseconds timeout, bool wait)
{
    std::unique_lock<std::mutex> lock(state.slotMtx);
    ReaderSlot slot;
    const auto available = [&state, &slot] {
        for (Size i = 0; i < state.readBusy.size(); ++i) {
            if (!state.readBusy[i] && state.readDbs[i] != nullptr) {
                slot = {i, state.readDbs[i]};
                return true;
            }
        }
        return false;
    };
    const auto allDead = [&state] {
        if (state.autoHealthCheck) {
            return false;
        }
        for (Size i = 0; i < state.readBusy.size(); ++i) {
            if (state.readBusy[i] || state.readDbs[i] != nullptr) {
                return false;
            }
        }
        return true;
    };
    if (!wait) {
        if (!available()) {
            return {};
        }
    } else {
        if (!Deadline(timeout).wait(state.slotCv, lock, [&] { return available() || allDead(); })) {
            return {};
        }
        if (allDead()) {
            NOVAINFRA_THROW(SqliteError("read: no healthy read connection available", SQLITE_CANTOPEN));
        }
    }
    state.readBusy[slot.index] = true;
    return slot;
}

// The lease is allocated before the connection is reserved and armed after,
// so a failed allocation never strands a reserved connection.
std::shared_ptr<WriteLease> leaseWriter(const std::shared_ptr<PoolState> &state,
                                        std::chrono::milliseconds timeout, bool wait)
{
    auto lease = std::make_shared<WriteLease>(state);
    lease->db = acquireWriter(*state, timeout, wait);
    if (lease->db == nullptr) {
        return nullptr;
    }
    lease->armed = true;
    return lease;
}

std::shared_ptr<ReadLease> leaseReader(const std::shared_ptr<PoolState> &state,
                                       std::chrono::milliseconds timeout, bool wait)
{
    auto lease = std::make_shared<ReadLease>(state);
    const ReaderSlot slot = acquireReader(*state, timeout, wait);
    if (slot.db == nullptr) {
        return nullptr;
    }
    lease->db = slot.db;
    lease->index = slot.index;
    lease->armed = true;
    return lease;
}
}  // namespace

std::optional<WriteConn> ConnectionPool::write(std::chrono::milliseconds timeout)
{
    auto lease = leaseWriter(state_, timeout, true);
    if (!lease) {
        return std::nullopt;
    }
    sqlite3 *db = lease->db;
    return WriteConn(db, std::move(lease));
}

WriteConn ConnectionPool::write()
{
    auto conn = write(kWaitForever);
    if (!conn) {
        NOVAINFRA_THROW(SqliteError("write: writer unavailable (internal error)"));
    }
    return std::move(*conn);
}

std::optional<WriteConn> ConnectionPool::tryWrite()
{
    auto lease = leaseWriter(state_, std::chrono::milliseconds::zero(), false);
    if (!lease) {
        return std::nullopt;
    }
    sqlite3 *db = lease->db;
    return WriteConn(db, std::move(lease));
}

std::optional<ReadConn> ConnectionPool::read(std::chrono::milliseconds timeout)
{
    auto lease = leaseReader(state_, timeout, true);
    if (!lease) {
        return std::nullopt;
    }
    sqlite3 *db = lease->db;
    return ReadConn(db, std::move(lease));
}

ReadConn ConnectionPool::read()
{
    auto conn = read(kWaitForever);
    if (!conn) {
        NOVAINFRA_THROW(SqliteError("read: no free slot (internal error)"));
    }
    return std::move(*conn);
}

std::optional<ReadConn> ConnectionPool::tryRead()
{
    auto lease = leaseReader(state_, std::chrono::milliseconds::zero(), false);
    if (!lease) {
        return std::nullopt;
    }
    sqlite3 *db = lease->db;
    return ReadConn(db, std::move(lease));
}

bool ConnectionPool::probe(sqlite3 *db) const
{
    if (!db) {
        return false;
    }
    sqlite3_stmt *stmt = nullptr;
    const int prepareRc = sqlite3_prepare_v2(db, "SELECT 1", -1, &stmt, nullptr);
    if (prepareRc != SQLITE_OK) {
        if (stmt) {
            sqlite3_finalize(stmt);
        }
        return false;
    }
    const int stepRc = sqlite3_step(stmt);
    const bool healthy = stepRc == SQLITE_ROW || stepRc == SQLITE_DONE;
    sqlite3_finalize(stmt);
    return healthy;
}

HealthCheckResult ConnectionPool::checkHealth()
{
    // Serialize concurrent health checks without holding healthMtx_ across slow
    // I/O or onPostOpen(), so lastHealthCheck()/healthCheckTotals()/destructor
    // never block or deadlock on an in-flight check.
    std::lock_guard<std::mutex> runLock(healthRunMtx_);
    HealthCheckResult result;

    // Reserve one idle slot at a time. Probe/open/onPostOpen can be slow and
    // must not hold the mutex used by all readers and lease destructors.
    for (Size i = 0; i < state_->readDbs.size(); ++i) {
        sqlite3 *db = nullptr;
        {
            std::lock_guard<std::mutex> lock(state_->slotMtx);
            if (state_->readBusy[i]) {
                ++result.skippedBusy;
                continue;
            }
            state_->readBusy[i] = true;
            db = state_->readDbs[i];
        }
        ++result.checked;
        if (probe(db)) {
            ++result.healthy;
        } else {
            if (db) {
                sqlite3_close_v2(db);
            }
            db = nullptr;
            NOVAINFRA_TRY
            {
                sqlite3 *replacement = openDb(true);
                NOVAINFRA_TRY
                {
                    applyConfig(replacement, false);
                }
                NOVAINFRA_CATCH_ALL_BODY({
                    sqlite3_close_v2(replacement);
                    NOVAINFRA_RETHROW_CURRENT();
                })
                db = replacement;
                ++result.replaced;
            }
            NOVAINFRA_CATCH_ALL_BODY({ ++result.failed; })
        }
        {
            std::lock_guard<std::mutex> lock(state_->slotMtx);
            state_->readDbs[i] = db;
            state_->readBusy[i] = false;
        }
        if (db != nullptr) {
            state_->slotCv.notify_one();
        } else {
            state_->slotCv.notify_all();
        }
    }

    // Reserve the writer without waiting so health checks never delay a write.
    bool reserved = false;
    sqlite3 *writer = nullptr;
    {
        std::lock_guard<std::mutex> lock(state_->writeMtx);
        if (!state_->writeBusy) {
            state_->writeBusy = true;
            state_->writeOwner = std::this_thread::get_id();
            writer = state_->writeDb;
            reserved = true;
        }
    }
    if (!reserved) {
        ++result.skippedBusy;
    } else {
        ++result.checked;
        if (probe(writer)) {
            ++result.healthy;
        } else {
            if (writer) {
                sqlite3_close_v2(writer);
            }
            writer = nullptr;
            NOVAINFRA_TRY
            {
                sqlite3 *replacement = openDb(false);
                NOVAINFRA_TRY
                {
                    applyConfig(replacement, true);
                }
                NOVAINFRA_CATCH_ALL_BODY({
                    sqlite3_close_v2(replacement);
                    NOVAINFRA_RETHROW_CURRENT();
                })
                writer = replacement;
                ++result.replaced;
            }
            NOVAINFRA_CATCH_ALL_BODY({ ++result.failed; })
        }
        {
            std::lock_guard<std::mutex> lock(state_->writeMtx);
            state_->writeDb = writer;
            state_->writeBusy = false;
            state_->writeOwner = std::thread::id{};
        }
        if (writer != nullptr) {
            state_->writeCv.notify_one();
        } else {
            state_->writeCv.notify_all();
        }
    }

    {
        std::lock_guard<std::mutex> statsLock(healthMtx_);
        lastHealthResult_ = result;
        healthTotals_.checked += result.checked;
        healthTotals_.healthy += result.healthy;
        healthTotals_.replaced += result.replaced;
        healthTotals_.failed += result.failed;
        healthTotals_.skippedBusy += result.skippedBusy;
    }
    return result;
}

HealthCheckResult ConnectionPool::lastHealthCheck() const
{
    std::lock_guard<std::mutex> lock(healthMtx_);
    return lastHealthResult_;
}

HealthCheckResult ConnectionPool::healthCheckTotals() const
{
    std::lock_guard<std::mutex> lock(healthMtx_);
    return healthTotals_;
}

void ConnectionPool::maintenanceLoop()
{
    using std::chrono::milliseconds;
    const auto healthInterval = milliseconds(config_.healthCheckIntervalMs);
    const auto checkpointInterval = milliseconds(config_.checkpointIntervalMs);
    auto nextHealth = SteadyClock::now() + healthInterval;
    auto nextCheckpoint = SteadyClock::now() + checkpointInterval;

    std::unique_lock<std::mutex> lock(healthMtx_);
    while (!healthStop_) {
        auto wakeAt = SteadyClock::time_point::max();
        if (config_.healthCheckIntervalMs != 0) {
            wakeAt = std::min(wakeAt, nextHealth);
        }
        if (config_.checkpointIntervalMs != 0) {
            wakeAt = std::min(wakeAt, nextCheckpoint);
        }
        if (healthCv_.wait_until(lock, wakeAt, [this] { return healthStop_; })) {
            break;
        }
        lock.unlock();
        const auto now = SteadyClock::now();
        if (config_.checkpointIntervalMs != 0 && now >= nextCheckpoint) {
            nextCheckpoint = now + checkpointInterval;
            NOVAINFRA_TRY
            {
                // Skip rather than queue behind application writes.
                if (auto writer = tryWrite()) {
                    const int rc =
                        sqlite3_wal_checkpoint_v2(writer->handle(), nullptr, SQLITE_CHECKPOINT_PASSIVE,
                                                  nullptr, nullptr);
                    if (rc != SQLITE_OK && rc != SQLITE_BUSY && rc != SQLITE_LOCKED) {
                        state_->report(rc, std::string("background checkpoint failed: ") +
                                               sqlite3_errmsg(writer->handle()));
                    }
                }
            }
            NOVAINFRA_CATCH_ALL_BODY({ state_->report(SQLITE_ERROR, "background checkpoint threw"); })
        }
        if (config_.healthCheckIntervalMs != 0 && now >= nextHealth) {
            nextHealth = now + healthInterval;
            NOVAINFRA_TRY
            {
                const auto result = checkHealth();
                if (result.failed != 0) {
                    state_->report(SQLITE_CANTOPEN, "health check could not replace " +
                                                        std::to_string(result.failed) + " connection(s)");
                }
            }
            NOVAINFRA_CATCH_ALL_BODY({ state_->report(SQLITE_ERROR, "health check threw"); })
        }
        lock.lock();
    }
}

void ConnectionPool::stopMaintenanceThread() NOVAINFRA_NOEXCEPT
{
    {
        std::lock_guard<std::mutex> lock(healthMtx_);
        healthStop_ = true;
    }
    healthCv_.notify_all();
    if (maintenanceThread_.joinable()) {
        maintenanceThread_.join();
    }
}

void ConnectionPool::integrityCheck()
{
    auto rows = read().query("PRAGMA integrity_check;");
    const auto rowValue = [](const Row &row) -> std::string {
        const auto it = row.find("integrity_check");
        if (it != row.end()) {
            return it->second;
        }
        return row.empty() ? std::string{} : row.begin()->second;
    };
    if (rows.size() != 1 || rowValue(rows[0]) != "ok") {
        std::ostringstream oss;
        oss << "integrity_check failed:";
        for (const auto &row : rows) {
            oss << " " << rowValue(row);
        }
        NOVAINFRA_THROW(SqliteError(oss.str()));
    }
}

void ConnectionPool::optimize()
{
    write().exec("PRAGMA optimize;");
}

CheckpointResult ConnectionPool::checkpoint(int mode)
{
    return checkpoint(mode, std::chrono::milliseconds(config_.busyTimeoutMs));
}

CheckpointResult ConnectionPool::checkpoint(int mode, std::chrono::milliseconds timeout)
{
    CheckpointResult result;
    const Deadline deadline(timeout);
    auto writer = write(timeout);
    if (!writer) {
        result.rc = SQLITE_BUSY;
        return result;
    }
    sqlite3 *db = writer->handle();
    const bool waitsForReaders = mode != SQLITE_CHECKPOINT_PASSIVE;
    struct BusyTimeoutGuard {
        sqlite3 *handle;
        int restoreMs;
        bool active;
        ~BusyTimeoutGuard()
        {
            if (active && handle) {
                sqlite3_busy_timeout(handle, restoreMs);
            }
        }
    } timeoutGuard{db, config_.busyTimeoutMs, waitsForReaders};
    if (waitsForReaders) {
        // SQLite waits for readers (and other processes) through the busy
        // handler; bound it by what is left of the caller's timeout.
        const auto left = deadline.remaining();
        const auto capped = std::min<std::chrono::milliseconds::rep>(
            left.count(), static_cast<std::chrono::milliseconds::rep>(std::numeric_limits<int>::max()));
        sqlite3_busy_timeout(db, static_cast<int>(capped));
    }
    result.rc = sqlite3_wal_checkpoint_v2(db, nullptr, mode, &result.walFrames, &result.checkpointedFrames);
    const std::string error = result.rc == SQLITE_OK ? std::string{} : sqlite3_errmsg(db);
    if (waitsForReaders) {
        timeoutGuard.active = false;
        sqlite3_busy_timeout(db, config_.busyTimeoutMs);
    }
    if (result.rc == SQLITE_LOCKED) {
        result.rc = SQLITE_BUSY;
    }
    if (result.rc != SQLITE_OK && result.rc != SQLITE_BUSY) {
        NOVAINFRA_THROW(SqliteError("checkpoint: " + error, result.rc));
    }
    return result;
}

}  // namespace sqlitepool
NOVAINFRA_NAMESPACE_END
