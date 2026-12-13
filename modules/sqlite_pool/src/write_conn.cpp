#include <novainfra/sqlite_pool/write_conn.h>
#include <novainfra/sqlite_pool/transaction.h>
#include <novainfra/sqlite_pool/sqlite_error.h>

#include "pool_state.h"

#include <utility>

NOVAINFRA_NAMESPACE_BEGIN
namespace sqlitepool {

namespace {
// Returns the SQLite result code; on failure stores the message in *error.
int execNoThrow(sqlite3 *db, const char *sql, std::string *error) NOVAINFRA_NOEXCEPT
{
    char *err = nullptr;
    const int rc = sqlite3_exec(db, sql, nullptr, nullptr, &err);
    if (rc != SQLITE_OK && error != nullptr) {
        NOVAINFRA_TRY
        {
            *error = err ? err : sqlite3_errstr(rc);
        }
        NOVAINFRA_CATCH_ALL_BODY({})
    }
    sqlite3_free(err);
    return rc;
}

void execOrThrow(sqlite3 *db, const std::string &sql, const char *context)
{
    std::string error;
    const int rc = execNoThrow(db, sql.c_str(), &error);
    if (rc != SQLITE_OK) {
        NOVAINFRA_THROW(SqliteError(std::string(context) + ": " + error, rc));
    }
}

const char *beginSql(TransactionMode mode)
{
    switch (mode) {
        case TransactionMode::Deferred:
            return "BEGIN DEFERRED";
        case TransactionMode::Exclusive:
            return "BEGIN EXCLUSIVE";
        case TransactionMode::Immediate:
        default:
            return "BEGIN IMMEDIATE";
    }
}
}  // namespace

WriteConn::WriteConn(sqlite3 *db, std::shared_ptr<WriteLease> lease) : db_(db), lease_(std::move(lease)) {}

WriteConn::WriteConn(WriteConn &&other) NOVAINFRA_NOEXCEPT : db_(other.db_), lease_(std::move(other.lease_))
{
    other.db_ = nullptr;
}

WriteConn &WriteConn::operator=(WriteConn &&other) NOVAINFRA_NOEXCEPT
{
    if (this != &other) {
        db_ = other.db_;
        lease_ = std::move(other.lease_);
        other.db_ = nullptr;
    }
    return *this;
}

WriteConn::~WriteConn() = default;

void WriteConn::exec(const std::string &sql)
{
    execOrThrow(db_, sql, "exec");
}

Statement WriteConn::prepare(const std::string &sql)
{
    if (db_ == nullptr) {
        NOVAINFRA_THROW(SqliteError("prepare: WriteConn was moved from", SQLITE_MISUSE));
    }
    sqlite3_stmt *s = nullptr;
    const int rc = sqlite3_prepare_v2(db_, sql.c_str(), static_cast<int>(sql.size()), &s, nullptr);
    if (rc != SQLITE_OK) {
        NOVAINFRA_THROW(SqliteError(std::string("prepare: ") + sqlite3_errmsg(db_), rc));
    }
    if (s == nullptr) {
        NOVAINFRA_THROW(SqliteError("prepare: empty SQL statement", SQLITE_MISUSE));
    }
    return Statement(s, lease_);
}

void WriteConn::begin()
{
    exec("BEGIN");
}
void WriteConn::commit()
{
    exec("COMMIT");
}
void WriteConn::rollback()
{
    exec("ROLLBACK");
}

bool WriteConn::inTransaction() const NOVAINFRA_NOEXCEPT
{
    return db_ != nullptr && sqlite3_get_autocommit(db_) == 0;
}

void WriteConn::transaction(std::function<void(WriteConn &)> f, TransactionMode mode)
{
    Transaction tx(*this, mode);
    f(*this);
    tx.commit();
}

Transaction::Transaction(WriteConn &conn, TransactionMode mode) : db_(conn.db_), lease_(conn.lease_)
{
    if (db_ == nullptr || !lease_) {
        NOVAINFRA_THROW(SqliteError("transaction: WriteConn was moved from", SQLITE_MISUSE));
    }
    if (sqlite3_get_autocommit(db_) == 0) {
        savepoint_ = "novainfra_sp_" + std::to_string(++lease_->nextSavepoint);
        execOrThrow(db_, "SAVEPOINT " + savepoint_, "savepoint");
    } else {
        execOrThrow(db_, beginSql(mode), "begin");
    }
    active_ = true;
}

Transaction::Transaction(Transaction &&other) NOVAINFRA_NOEXCEPT
    : db_(other.db_),
      lease_(std::move(other.lease_)),
      savepoint_(std::move(other.savepoint_)),
      active_(other.active_)
{
    other.db_ = nullptr;
    other.active_ = false;
}

Transaction::~Transaction()
{
    if (!active_) {
        return;
    }
    std::string error;
    const int rc = rollbackNoThrow(&error);
    if (rc != SQLITE_OK && lease_) {
        lease_->state->report(rc, "transaction rollback in destructor failed: " + error);
    }
}

void Transaction::commit()
{
    if (!active_) {
        NOVAINFRA_THROW(SqliteError("commit: transaction is not active", SQLITE_MISUSE));
    }
    if (nested()) {
        std::string error;
        const int rc = execNoThrow(db_, ("RELEASE " + savepoint_).c_str(), &error);
        if (rc != SQLITE_OK) {
            if (sqlite3_get_autocommit(db_) != 0) {
                active_ = false;
            }
            NOVAINFRA_THROW(SqliteError("release savepoint: " + error, rc));
        }
    } else {
        std::string error;
        const int rc = execNoThrow(db_, "COMMIT", &error);
        if (rc != SQLITE_OK) {
            // SQLITE_BUSY leaves the transaction open (retryable / rollback);
            // other errors may have rolled it back already.
            if (sqlite3_get_autocommit(db_) != 0) {
                active_ = false;
            }
            NOVAINFRA_THROW(SqliteError("commit: " + error, rc));
        }
    }
    active_ = false;
}

void Transaction::rollback()
{
    if (!active_) {
        return;
    }
    std::string error;
    const int rc = rollbackNoThrow(&error);
    if (rc != SQLITE_OK) {
        NOVAINFRA_THROW(SqliteError("rollback: " + error, rc));
    }
}

int Transaction::rollbackNoThrow(std::string *error) NOVAINFRA_NOEXCEPT
{
    if (sqlite3_get_autocommit(db_) != 0) {
        // SQLite already rolled the whole transaction back (e.g. SQLITE_FULL,
        // SQLITE_IOERR, or an outer guard finished first).
        active_ = false;
        return SQLITE_OK;
    }
    int rc = SQLITE_OK;
    if (!nested()) {
        rc = execNoThrow(db_, "ROLLBACK", error);
    } else {
        std::string sql;
        NOVAINFRA_TRY
        {
            sql = "ROLLBACK TO " + savepoint_ + "; RELEASE " + savepoint_;
        }
        NOVAINFRA_CATCH_ALL_BODY({ return SQLITE_NOMEM; })
        rc = execNoThrow(db_, sql.c_str(), error);
    }
    if (rc == SQLITE_OK || sqlite3_get_autocommit(db_) != 0) {
        active_ = false;
    }
    return rc;
}

}  // namespace sqlitepool
NOVAINFRA_NAMESPACE_END
