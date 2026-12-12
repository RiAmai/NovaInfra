#pragma once

// Internal pool state shared by ConnectionPool, its leases, WriteConn and
// Transaction. Not installed.

#include <novainfra/sqlite_pool/types.h>
#include <novainfra/core/macros.h>

#include <condition_variable>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

NOVAINFRA_NAMESPACE_BEGIN
namespace sqlitepool {

struct PoolState {
    ~PoolState()
    {
        for (sqlite3 *db : readDbs) {
            if (db) {
                sqlite3_close_v2(db);
            }
        }
        if (writeDb) {
            sqlite3_close_v2(writeDb);
        }
    }

    // Report an error that has no caller to throw to. Never throws.
    void report(int code, const std::string &message) const NOVAINFRA_NOEXCEPT
    {
        if (onError) {
            NOVAINFRA_TRY
            {
                onError(code, message);
                return;
            }
            NOVAINFRA_CATCH_ALL_BODY({})
        }
        std::fprintf(stderr, "novainfra sqlite_pool: %s (sqlite code %d)\n", message.c_str(), code);
    }

    // Roll back a transaction left open on a connection that is being returned.
    void rollbackAbandoned(sqlite3 *db, const char *kind) const NOVAINFRA_NOEXCEPT
    {
        if (db == nullptr || sqlite3_get_autocommit(db) != 0) {
            return;
        }
        char *err = nullptr;
        const int rc = sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, &err);
        NOVAINFRA_TRY
        {
            std::string message = std::string(kind) + " connection released with an open transaction; ";
            if (rc == SQLITE_OK) {
                message += "rolled back";
            } else {
                message += std::string("rollback failed: ") + (err ? err : sqlite3_errstr(rc));
            }
            report(rc == SQLITE_OK ? SQLITE_ABORT_ROLLBACK : rc, message);
        }
        NOVAINFRA_CATCH_ALL_BODY({})
        sqlite3_free(err);
    }

    PoolErrorHandler onError;
    bool autoHealthCheck{false};

    // Writer: a single handle guarded by a busy flag rather than a held mutex,
    // so a lease may be released on any thread and re-entrant acquisition on
    // the owning thread can be detected.
    std::mutex writeMtx;
    std::condition_variable writeCv;  // writer released or (re)installed
    sqlite3 *writeDb{nullptr};
    bool writeBusy{false};
    std::thread::id writeOwner{};

    // Readers. slotCv is waited on only by read() callers.
    std::mutex slotMtx;
    std::condition_variable slotCv;
    std::vector<sqlite3 *> readDbs;
    std::vector<Uint8> readBusy;
};

struct WriteLease {
    explicit WriteLease(std::shared_ptr<PoolState> s) : state(std::move(s)) {}
    ~WriteLease()
    {
        if (!armed) {
            return;
        }
        state->rollbackAbandoned(db, "write");
        {
            std::lock_guard<std::mutex> lock(state->writeMtx);
            state->writeBusy = false;
            state->writeOwner = std::thread::id{};
        }
        // Exactly one writer can proceed; a waiter that times out concurrently
        // re-checks the predicate, so the notification cannot be lost.
        state->writeCv.notify_one();
    }
    WriteLease(const WriteLease &) = delete;
    WriteLease &operator=(const WriteLease &) = delete;

    std::shared_ptr<PoolState> state;
    sqlite3 *db{nullptr};
    bool armed{false};  // set once the writer is actually reserved
    Uint64 nextSavepoint{0};
};

}  // namespace sqlitepool
NOVAINFRA_NAMESPACE_END
