#pragma once

#include <novainfra/sqlite_pool/export.h>


#include <novainfra/sqlite_pool/types.h>
#include <novainfra/sqlite_pool/statement.h>

#include <novainfra/core/macros.h>
#include <mutex>
#include <condition_variable>
#include <memory>


NOVAINFRA_NAMESPACE_BEGIN
namespace sqlitepool {

class NOVAINFRA_SQLITE_POOL_API ReadConn
{
public:
    ReadConn() = delete;
    NOVAINFRA_DISABLE_COPY(ReadConn)
    ReadConn(ReadConn &&) NOVAINFRA_NOEXCEPT;
    ReadConn &operator=(ReadConn &&) NOVAINFRA_NOEXCEPT;
    ~ReadConn();

    RowSet query(const std::string &sql);
    Statement prepare(const std::string &sql);
    sqlite3 *handle() const NOVAINFRA_NOEXCEPT { return db_; }

private:
    friend class ConnectionPool;
    ReadConn(sqlite3 *db, std::shared_ptr<void> lease);

    sqlite3 *db_{nullptr};
    std::shared_ptr<void> lease_{};
};

}  // namespace sqlitepool
NOVAINFRA_NAMESPACE_END
