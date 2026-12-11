#pragma once

#include <novainfra/sqlite_pool/export.h>

#include <novainfra/sqlite_pool/types.h>
#include <novainfra/sqlite_pool/statement.h>

#include <novainfra/core/macros.h>
#include <functional>
#include <memory>


NOVAINFRA_NAMESPACE_BEGIN
namespace sqlitepool {

struct WriteLease;
class Transaction;

// The pool's single write connection. Holding a WriteConn (or a Statement
// prepared from it, or a Transaction) keeps the writer leased. When the last of
// them is released, an open transaction is rolled back and reported through
// PoolOptions::onError, so a forgotten COMMIT never leaks into the next writer.
class NOVAINFRA_SQLITE_POOL_API WriteConn
{
public:
    WriteConn() = delete;
    NOVAINFRA_DISABLE_COPY(WriteConn)
    WriteConn(WriteConn &&) NOVAINFRA_NOEXCEPT;
    WriteConn &operator=(WriteConn &&) NOVAINFRA_NOEXCEPT;
    ~WriteConn();

    void exec(const std::string &sql);
    Statement prepare(const std::string &sql);

    [[deprecated("use sqlitepool::Transaction or WriteConn::transaction()")]] void begin();
    [[deprecated("use sqlitepool::Transaction or WriteConn::transaction()")]] void commit();
    void rollback();

    // Runs f() inside a Transaction: committed when f returns, rolled back when
    // it throws. Nested calls (or a call inside an open Transaction) use a
    // SAVEPOINT, so only the inner work is rolled back.
    void transaction(std::function<void(WriteConn &)> f, TransactionMode mode = TransactionMode::Immediate);

    // True while a transaction (or savepoint) is open on the connection.
    bool inTransaction() const NOVAINFRA_NOEXCEPT;

    sqlite3 *handle() const NOVAINFRA_NOEXCEPT { return db_; }

private:
    friend class ConnectionPool;
    friend class Transaction;
    WriteConn(sqlite3 *db, std::shared_ptr<WriteLease> lease);

    sqlite3 *db_{nullptr};
    std::shared_ptr<WriteLease> lease_{};
};

}  // namespace sqlitepool
NOVAINFRA_NAMESPACE_END
