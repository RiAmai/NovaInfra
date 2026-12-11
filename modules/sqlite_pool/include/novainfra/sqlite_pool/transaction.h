#pragma once

#include <novainfra/sqlite_pool/export.h>

#include <novainfra/sqlite_pool/types.h>
#include <novainfra/sqlite_pool/write_conn.h>

#include <novainfra/core/macros.h>
#include <memory>
#include <string>

NOVAINFRA_NAMESPACE_BEGIN
namespace sqlitepool {

// RAII transaction on a WriteConn.
//
//   auto writer = pool.write();
//   sqlitepool::Transaction tx(writer);   // BEGIN IMMEDIATE
//   writer.exec("...");
//   tx.commit();                          // otherwise rolled back in ~Transaction
//
// If a transaction is already open on the connection, the guard opens a
// SAVEPOINT instead (the mode is ignored); commit() releases it and rollback()
// undoes only the work done since it was opened. Guards must be finished in
// reverse order of creation.
//
// The guard keeps the write lease, so it stays valid if the WriteConn it was
// created from is moved or destroyed. Rollback failures in the destructor are
// reported through PoolOptions::onError.
class NOVAINFRA_SQLITE_POOL_API Transaction
{
public:
    explicit Transaction(WriteConn &conn, TransactionMode mode = TransactionMode::Immediate);
    NOVAINFRA_DISABLE_COPY(Transaction)
    Transaction(Transaction &&other) NOVAINFRA_NOEXCEPT;
    Transaction &operator=(Transaction &&) = delete;
    ~Transaction();

    // COMMIT (or RELEASE for a savepoint). On failure the guard stays active
    // and the transaction is rolled back by rollback() or the destructor
    // (unless SQLite already rolled it back).
    void commit();
    // ROLLBACK (or ROLLBACK TO + RELEASE for a savepoint). No-op if inactive.
    void rollback();

    bool active() const NOVAINFRA_NOEXCEPT { return active_; }
    bool nested() const NOVAINFRA_NOEXCEPT { return !savepoint_.empty(); }

private:
    int rollbackNoThrow(std::string *error) NOVAINFRA_NOEXCEPT;

    sqlite3 *db_{nullptr};
    std::shared_ptr<WriteLease> lease_{};
    std::string savepoint_{};
    bool active_{false};
};

}  // namespace sqlitepool
NOVAINFRA_NAMESPACE_END
