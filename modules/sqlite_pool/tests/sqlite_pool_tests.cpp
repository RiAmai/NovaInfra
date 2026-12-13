#include <novainfra/sqlite_pool/connection_pool.h>
#include <novainfra/sqlite_pool/sqlite_error.h>
#include <novainfra/sqlite_pool/transaction.h>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <mutex>
#include <optional>
#include <string>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <vector>

namespace {

class TempDatabase
{
public:
    TempDatabase()
        : path_(std::filesystem::temp_directory_path() /
                ("novainfra_sqlite_pool_" +
                 std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".db"))
    {
    }
    ~TempDatabase()
    {
        std::error_code error;
        std::filesystem::remove(path_, error);
        std::filesystem::remove(path_.string() + "-wal", error);
        std::filesystem::remove(path_.string() + "-shm", error);
    }
    const std::string &string() const { return pathString_; }
    const std::filesystem::path &path() const { return path_; }

private:
    std::filesystem::path path_;
    std::string pathString_{path_.string()};
};

novainfra::sqlitepool::PoolOptions oneReader()
{
    novainfra::sqlitepool::PoolOptions config;
    config.readConnections = 1;
    return config;
}

int DenyAllAuthorizer(void *, int, const char *, const char *, const char *, const char *)
{
    return SQLITE_DENY;
}

namespace sp = novainfra::sqlitepool;

// Collects PoolOptions::onError reports (called from any thread).
class ErrorLog
{
public:
    sp::PoolErrorHandler handler()
    {
        return [this](int code, const std::string &message) {
            std::lock_guard<std::mutex> lock(mutex_);
            entries_.emplace_back(code, message);
        };
    }
    std::size_t size() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return entries_.size();
    }
    std::string text() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        std::string all;
        for (const auto &entry : entries_) {
            all += std::to_string(entry.first) + ": " + entry.second + "\n";
        }
        return all;
    }

private:
    mutable std::mutex mutex_;
    std::vector<std::pair<int, std::string>> entries_;
};

std::size_t countRows(sp::ConnectionPool &pool, const std::string &table)
{
    return static_cast<std::size_t>(
        std::stoul(pool.read().query("SELECT COUNT(*) AS n FROM " + table).front().at("n")));
}

long long elapsedMs(std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start)
        .count();
}

TEST(SqlitePool, DefaultAndExplicitReaderPoolSizes)
{
    TempDatabase database;
    novainfra::sqlitepool::ConnectionPool defaults(database.string());
    EXPECT_GE(defaults.readPoolSize(), 4U);

    auto config = oneReader();
    novainfra::sqlitepool::ConnectionPool explicitPool(database.string(), config);
    EXPECT_EQ(explicitPool.readPoolSize(), 1U);
}

TEST(SqlitePool, TransactionCommitsAndRollsBack)
{
    TempDatabase database;
    novainfra::sqlitepool::ConnectionPool pool(database.string(), oneReader());
    pool.write().exec("CREATE TABLE values_table(value INTEGER NOT NULL)");

    pool.write().transaction([](novainfra::sqlitepool::WriteConn &db) {
        db.prepare("INSERT INTO values_table(value) VALUES(?)").bind(1, 7).exec();
    });
    EXPECT_THROW(pool.write().transaction([](novainfra::sqlitepool::WriteConn &db) {
        db.prepare("INSERT INTO values_table(value) VALUES(?)").bind(1, 9).exec();
        throw std::runtime_error("rollback");
    }),
                 std::runtime_error);

    const auto rows = pool.read().query("SELECT value FROM values_table ORDER BY value");
    ASSERT_EQ(rows.size(), 1U);
    EXPECT_EQ(rows[0].at("value"), "7");
}

TEST(SqlitePool, BindingAndColumnAccessWork)
{
    TempDatabase database;
    novainfra::sqlitepool::ConnectionPool pool(database.string(), oneReader());
    auto db = pool.write();
    db.exec("CREATE TABLE items(id INTEGER, name TEXT, score REAL, note TEXT)");
    auto insert = db.prepare("INSERT INTO items VALUES(:id, :name, :score, :note)");
    insert.bind(":id", 42)
        .bind(":name", std::string("answer"))
        .bind(":score", 2.5)
        .bind(":note", nullptr)
        .exec();

    auto statement = pool.read().prepare("SELECT id, name, score, note FROM items");
    ASSERT_TRUE(statement.step());
    EXPECT_EQ(statement.columnInt(0), 42);
    EXPECT_EQ(statement.columnText(1), "answer");
    EXPECT_DOUBLE_EQ(statement.columnDouble(2), 2.5);
    EXPECT_TRUE(statement.columnNull(3));
    EXPECT_EQ(statement.columnCount(), 4);
    EXPECT_EQ(statement.columnName(1), "name");
    EXPECT_FALSE(statement.step());
}

TEST(SqlitePool, TextAccessPreservesEmbeddedNulls)
{
    TempDatabase database;
    novainfra::sqlitepool::ConnectionPool pool(database.string(), oneReader());
    pool.write().exec("CREATE TABLE text_values(value TEXT)");
    pool.write().exec("INSERT INTO text_values(value) VALUES(CAST(X'610062' AS TEXT)), (NULL)");

    auto statement = pool.read().prepare("SELECT value FROM text_values ORDER BY rowid");
    ASSERT_TRUE(statement.step());
    const auto view = statement.columnTextView(0);
    EXPECT_EQ(view.size(), 3U);
    EXPECT_EQ(view, std::string_view("a\0b", 3));
    EXPECT_EQ(statement.columnText(0), std::string("a\0b", 3));

    ASSERT_TRUE(statement.step());
    EXPECT_TRUE(statement.columnNull(0));
    EXPECT_TRUE(statement.columnTextView(0).empty());
    EXPECT_FALSE(statement.step());
}

TEST(SqlitePool, MaterializedRowsPreserveNamesValuesAndEmbeddedNulls)
{
    TempDatabase database;
    novainfra::sqlitepool::ConnectionPool pool(database.string(), oneReader());
    const auto rows = pool.read().query("SELECT 9223372036854775807 AS integer_value, 2.5 AS real_value, "
                                        "CAST(X'780079' AS TEXT) AS text_value, NULL AS null_value");

    ASSERT_EQ(rows.size(), 1U);
    EXPECT_EQ(rows[0].at("integer_value"), "9223372036854775807");
    EXPECT_EQ(rows[0].at("real_value"), "2.5");
    EXPECT_EQ(rows[0].at("text_value"), std::string("x\0y", 3));
    EXPECT_EQ(rows[0].at("null_value"), "");
}

TEST(SqlitePool, MaterializedRowsKeepLastDuplicateColumnName)
{
    TempDatabase database;
    novainfra::sqlitepool::ConnectionPool pool(database.string(), oneReader());
    const auto rows = pool.read().query("SELECT 1 AS duplicate, 2 AS duplicate");

    ASSERT_EQ(rows.size(), 1U);
    ASSERT_EQ(rows[0].size(), 1U);
    EXPECT_EQ(rows[0].at("duplicate"), "2");
}

TEST(SqlitePool, ReadSlotIsReleasedAndStatementKeepsLease)
{
    TempDatabase database;
    novainfra::sqlitepool::Statement statement;
    {
        novainfra::sqlitepool::ConnectionPool pool(database.string(), oneReader());
        pool.write().exec("CREATE TABLE items(value INTEGER)");
        auto reader = pool.read();
        statement = reader.prepare("SELECT 1 AS value");
    }
    ASSERT_TRUE(statement.step());
    EXPECT_EQ(statement.columnInt(0), 1);
    EXPECT_FALSE(statement.step());
}

TEST(SqlitePool, SecondReaderWaitsForFirstReader)
{
    TempDatabase database;
    novainfra::sqlitepool::ConnectionPool pool(database.string(), oneReader());
    std::future<std::size_t> waiting;
    {
        auto first = pool.read();
        waiting = std::async(std::launch::async, [&pool] {
            auto second = pool.read();
            return second.query("SELECT 1").size();
        });
        EXPECT_EQ(waiting.wait_for(std::chrono::milliseconds(50)), std::future_status::timeout);
    }
    EXPECT_EQ(waiting.get(), 1U);
}

TEST(SqlitePool, InvalidSqlReportsSqliteError)
{
    TempDatabase database;
    novainfra::sqlitepool::ConnectionPool pool(database.string(), oneReader());
    EXPECT_THROW(pool.read().query("SELECT definitely_missing"), novainfra::sqlitepool::SqliteError);
    EXPECT_THROW(pool.write().prepare("SELECT :missing").bind(":unknown", 1),
                 novainfra::sqlitepool::SqliteError);
}

TEST(SqlitePool, IntegrityAndPostOpenAreAvailable)
{
    TempDatabase database;
    std::atomic<int> opened{0};
    auto config = oneReader();
    config.onPostOpen = [&opened](sqlite3 *, bool) { ++opened; };
    novainfra::sqlitepool::ConnectionPool pool(database.string(), config);
    EXPECT_EQ(opened.load(), 2);
    EXPECT_NO_THROW(pool.integrityCheck());
    EXPECT_NO_THROW(pool.optimize());
    EXPECT_NO_THROW(pool.checkpoint());
}

TEST(SqlitePool, HealthCheckReplacesUnhealthyReadAndWriteConnections)
{
    TempDatabase database;
    auto config = oneReader();
    config.healthCheckIntervalMs = 0;
    novainfra::sqlitepool::ConnectionPool pool(database.string(), config);

    {
        auto reader = pool.read();
        ASSERT_EQ(sqlite3_set_authorizer(reader.handle(), DenyAllAuthorizer, nullptr), SQLITE_OK);
    }
    {
        auto writer = pool.write();
        ASSERT_EQ(sqlite3_set_authorizer(writer.handle(), DenyAllAuthorizer, nullptr), SQLITE_OK);
    }

    const auto result = pool.checkHealth();
    EXPECT_EQ(result.checked, 2U);
    EXPECT_EQ(result.healthy, 0U);
    EXPECT_EQ(result.replaced, 2U);
    EXPECT_EQ(result.failed, 0U);

    auto reader = pool.read();
    EXPECT_NO_THROW(reader.query("SELECT 1"));
    auto writer = pool.write();
    EXPECT_NO_THROW(writer.exec("SELECT 1"));
    EXPECT_EQ(pool.lastHealthCheck().replaced, 2U);
}

TEST(SqlitePool, HealthCheckSkipsBusyReaders)
{
    TempDatabase database;
    novainfra::sqlitepool::ConnectionPool pool(database.string(), oneReader());
    auto reader = pool.read();

    const auto result = pool.checkHealth();
    EXPECT_EQ(result.skippedBusy, 1U);
    EXPECT_EQ(result.checked, 1U);  // the idle writer
    EXPECT_EQ(result.healthy, 1U);
}

TEST(SqlitePool, HealthCheckRetriesFailedReplacement)
{
    TempDatabase database;
    std::atomic<bool> failOpen{false};
    auto config = oneReader();
    config.healthCheckIntervalMs = 0;
    config.onPostOpen = [&failOpen](sqlite3 *, bool) {
        if (failOpen.load()) {
            throw std::runtime_error("injected replacement failure");
        }
    };
    novainfra::sqlitepool::ConnectionPool pool(database.string(), config);
    {
        auto reader = pool.read();
        ASSERT_EQ(sqlite3_set_authorizer(reader.handle(), DenyAllAuthorizer, nullptr), SQLITE_OK);
    }

    failOpen.store(true);
    const auto failed = pool.checkHealth();
    EXPECT_EQ(failed.failed, 1U);
    EXPECT_EQ(failed.replaced, 0U);

    failOpen.store(false);
    const auto recovered = pool.checkHealth();
    EXPECT_EQ(recovered.replaced, 1U);
    EXPECT_NO_THROW(pool.read().query("SELECT 1"));
}

TEST(SqlitePool, BackgroundHealthCheckRunsAtConfiguredInterval)
{
    TempDatabase database;
    auto config = oneReader();
    config.healthCheckIntervalMs = 10;
    novainfra::sqlitepool::ConnectionPool pool(database.string(), config);
    {
        auto reader = pool.read();
        ASSERT_EQ(sqlite3_set_authorizer(reader.handle(), DenyAllAuthorizer, nullptr), SQLITE_OK);
    }

    // lastHealthCheck() is overwritten by the next run 10 ms later, so a
    // poller on a loaded machine can miss the run that replaced the reader.
    // The cumulative totals cannot be missed.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (pool.healthCheckTotals().replaced == 0U && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    EXPECT_GE(pool.healthCheckTotals().replaced, 1U);
    EXPECT_NO_THROW(pool.read().query("SELECT 1"));
}

TEST(SqlitePool, ConcurrentReads)
{
    TempDatabase database;
    auto config = oneReader();
    config.readConnections = 4;
    novainfra::sqlitepool::ConnectionPool pool(database.string(), config);
    pool.write().exec("CREATE TABLE data(id INTEGER PRIMARY KEY, value TEXT)");
    for (int i = 0; i < 100; ++i) {
        pool.write().exec("INSERT INTO data(id, value) VALUES(" + std::to_string(i) + ", 'item_" +
                          std::to_string(i) + "')");
    }

    constexpr int numReaders = 8;
    constexpr int readsPerThread = 50;
    std::vector<std::thread> readers;
    std::atomic<int> totalReads{0};
    std::atomic<int> errors{0};

    for (int i = 0; i < numReaders; ++i) {
        readers.emplace_back([&pool, &totalReads, &errors]() {
            for (int j = 0; j < readsPerThread; ++j) {
                try {
                    auto rows = pool.read().query("SELECT COUNT(*) as count FROM data");
                    if (rows.size() == 1 && rows[0].at("count") == "100") {
                        ++totalReads;
                    }
                } catch (...) {
                    ++errors;
                }
            }
        });
    }

    for (auto &t : readers) {
        t.join();
    }

    EXPECT_EQ(totalReads.load(), numReaders * readsPerThread);
    EXPECT_EQ(errors.load(), 0);
}

TEST(SqlitePool, ConcurrentWritesAndReads)
{
    TempDatabase database;
    auto config = oneReader();
    config.readConnections = 4;
    novainfra::sqlitepool::ConnectionPool pool(database.string(), config);
    pool.write().exec("CREATE TABLE counters(id INTEGER PRIMARY KEY, value INTEGER DEFAULT 0)");
    pool.write().exec("INSERT INTO counters(id, value) VALUES(1, 0)");

    constexpr int numWriters = 3;
    constexpr int numReaders = 3;
    constexpr int writesPerThread = 20;
    constexpr int readsPerThread = 30;

    std::atomic<int> successfulWrites{0};
    std::atomic<int> successfulReads{0};

    std::vector<std::thread> writers;
    for (int i = 0; i < numWriters; ++i) {
        writers.emplace_back([&pool, &successfulWrites]() {
            for (int j = 0; j < writesPerThread; ++j) {
                try {
                    pool.write().exec("UPDATE counters SET value = value + 1 WHERE id = 1");
                    ++successfulWrites;
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                } catch (...) {
                    // Write failed
                }
            }
        });
    }

    std::vector<std::thread> readers;
    for (int i = 0; i < numReaders; ++i) {
        readers.emplace_back([&pool, &successfulReads]() {
            for (int j = 0; j < readsPerThread; ++j) {
                try {
                    auto rows = pool.read().query("SELECT value FROM counters WHERE id = 1");
                    if (rows.size() == 1) {
                        ++successfulReads;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                } catch (...) {
                    // Read failed
                }
            }
        });
    }

    for (auto &t : writers) {
        t.join();
    }
    for (auto &t : readers) {
        t.join();
    }

    EXPECT_EQ(successfulWrites.load(), numWriters * writesPerThread);
    EXPECT_EQ(successfulReads.load(), numReaders * readsPerThread);

    // Verify final counter value
    auto rows = pool.read().query("SELECT value FROM counters WHERE id = 1");
    ASSERT_EQ(rows.size(), 1U);
    EXPECT_EQ(rows[0].at("value"), std::to_string(numWriters * writesPerThread));
}

TEST(SqlitePool, ConcurrentTransactions)
{
    TempDatabase database;
    novainfra::sqlitepool::ConnectionPool pool(database.string());
    pool.write().exec("CREATE TABLE accounts(id INTEGER PRIMARY KEY, balance INTEGER)");
    pool.write().exec("INSERT INTO accounts(id, balance) VALUES(1, 1000), (2, 1000)");

    constexpr int numTransfers = 50;
    std::atomic<int> successfulTransfers{0};
    std::atomic<int> failedTransfers{0};

    std::vector<std::thread> transferThreads;
    for (int i = 0; i < numTransfers; ++i) {
        transferThreads.emplace_back([&pool, &successfulTransfers, &failedTransfers, i]() {
            try {
                pool.write().transaction([i](novainfra::sqlitepool::WriteConn &db) {
                    // Transfer 10 from account 1 to account 2
                    db.exec("UPDATE accounts SET balance = balance - 10 WHERE id = 1");
                    db.exec("UPDATE accounts SET balance = balance + 10 WHERE id = 2");
                    if (i % 10 == 0) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    }
                });
                ++successfulTransfers;
            } catch (...) {
                ++failedTransfers;
            }
        });
    }

    for (auto &t : transferThreads) {
        t.join();
    }

    EXPECT_EQ(successfulTransfers.load(), numTransfers);
    EXPECT_EQ(failedTransfers.load(), 0);

    // Verify balances
    auto rows = pool.read().query("SELECT id, balance FROM accounts ORDER BY id");
    ASSERT_EQ(rows.size(), 2U);
    EXPECT_EQ(rows[0].at("balance"), std::to_string(1000 - numTransfers * 10));
    EXPECT_EQ(rows[1].at("balance"), std::to_string(1000 + numTransfers * 10));
}

TEST(SqlitePool, StressTestReadPoolExhaustion)
{
    TempDatabase database;
    auto config = oneReader();
    config.readConnections = 2;
    novainfra::sqlitepool::ConnectionPool pool(database.string(), config);
    pool.write().exec("CREATE TABLE items(id INTEGER)");
    pool.write().exec("INSERT INTO items VALUES(1), (2), (3)");

    constexpr int numThreads = 10;
    constexpr int operationsPerThread = 20;
    std::atomic<int> completedOps{0};

    std::vector<std::thread> threads;
    for (int i = 0; i < numThreads; ++i) {
        threads.emplace_back([&pool, &completedOps]() {
            for (int j = 0; j < operationsPerThread; ++j) {
                auto reader = pool.read();  // Will block if pool is exhausted
                auto rows = reader.query("SELECT COUNT(*) FROM items");
                if (rows.size() == 1) {
                    ++completedOps;
                }
            }
        });
    }

    for (auto &t : threads) {
        t.join();
    }

    EXPECT_EQ(completedOps.load(), numThreads * operationsPerThread);
}

TEST(SqlitePool, MaterializedDoublePreservesRoundTripPrecision)
{
    TempDatabase database;
    novainfra::sqlitepool::ConnectionPool pool(database.string(), oneReader());
    for (double value : {1.2345678901234567, 1e-200, 1e200, -1.2345678901234567}) {
        auto statement = pool.read().prepare("SELECT ? AS value");
        auto rows = statement.bind(1, value).query();
        ASSERT_EQ(rows.size(), 1U);
        EXPECT_EQ(std::stod(rows.front().at("value")), value);
    }
}

TEST(SqlitePool, SlowReadReplacementDoesNotBlockOtherReaderSlots)
{
    TempDatabase database;
    auto config = oneReader();
    config.readConnections = 2;
    std::atomic<bool> replacing{false};
    std::promise<void> entered, release;
    auto gate = release.get_future().share();
    config.onPostOpen = [&](sqlite3 *, bool writer) {
        if (!writer && replacing.load()) {
            entered.set_value();
            gate.wait();
        }
    };
    novainfra::sqlitepool::ConnectionPool pool(database.string(), config);
    {
        auto reader = pool.read();
        sqlite3_set_authorizer(reader.handle(), DenyAllAuthorizer, nullptr);
    }
    replacing.store(true);
    auto health = std::async(std::launch::async, [&] { return pool.checkHealth(); });
    entered.get_future().wait();
    auto query = std::async(std::launch::async, [&] { return pool.read().query("SELECT 42 AS value"); });
    const auto ready = query.wait_for(std::chrono::seconds(1));
    release.set_value();
    EXPECT_EQ(ready, std::future_status::ready);
    EXPECT_EQ(query.get().front().at("value"), "42");
    EXPECT_EQ(health.get().replaced, 1U);
}

// ---------------------------------------------------------------------------
// Transactions

TEST(SqlitePool, WriteConnReleasedWithOpenTransactionIsRolledBackAndReported)
{
    TempDatabase database;
    ErrorLog errors;
    auto config = oneReader();
    config.onError = errors.handler();
    sp::ConnectionPool pool(database.string(), config);
    pool.write().exec("CREATE TABLE items(value INTEGER)");

    EXPECT_THROW(
        {
            auto writer = pool.write();
            writer.exec("BEGIN");
            writer.exec("INSERT INTO items VALUES(1)");
            throw std::runtime_error("forgot to commit");
        },
        std::runtime_error);

    EXPECT_EQ(errors.size(), 1U) << errors.text();
    EXPECT_NE(errors.text().find("open transaction"), std::string::npos) << errors.text();
    auto writer = pool.write();
    EXPECT_FALSE(writer.inTransaction());
    // The next writer starts from a clean connection instead of joining the
    // abandoned transaction.
    sp::Transaction tx(writer);
    writer.exec("INSERT INTO items VALUES(2)");
    tx.commit();
    EXPECT_EQ(countRows(pool, "items"), 1U);
}

TEST(SqlitePool, StatementKeepsWriterLeasedUntilItIsDestroyed)
{
    TempDatabase database;
    ErrorLog errors;
    auto config = oneReader();
    config.onError = errors.handler();
    sp::ConnectionPool pool(database.string(), config);
    pool.write().exec("CREATE TABLE items(value INTEGER)");

    sp::Statement insert;
    {
        auto writer = pool.write();
        writer.exec("BEGIN IMMEDIATE");
        insert = writer.prepare("INSERT INTO items VALUES(?)");
    }
    // The statement still holds the lease: the transaction stays open and the
    // writer is not available yet.
    insert.bind(1, 1).exec();
    EXPECT_EQ(errors.size(), 0U);
    std::thread([&pool] { EXPECT_FALSE(pool.tryWrite().has_value()); }).join();

    // Release on another thread: allowed now that the lease is not a mutex.
    std::thread([statement = std::move(insert)]() mutable { sp::Statement dropped = std::move(statement); })
        .join();
    EXPECT_EQ(errors.size(), 1U) << errors.text();
    auto writer = pool.write(std::chrono::seconds(5));
    ASSERT_TRUE(writer.has_value());
    EXPECT_FALSE(writer->inTransaction());
    EXPECT_EQ(countRows(pool, "items"), 0U);
}

TEST(SqlitePool, ReadConnReleasedWithOpenTransactionIsRolledBack)
{
    TempDatabase database;
    ErrorLog errors;
    auto config = oneReader();
    config.onError = errors.handler();
    sp::ConnectionPool pool(database.string(), config);
    {
        auto reader = pool.read();
        reader.query("BEGIN");
        reader.query("SELECT 1");
    }
    EXPECT_EQ(errors.size(), 1U) << errors.text();
    auto reader = pool.read();
    EXPECT_NE(sqlite3_get_autocommit(reader.handle()), 0);
}

TEST(SqlitePool, TransactionGuardCommitsOrRollsBackOnDestruction)
{
    TempDatabase database;
    sp::ConnectionPool pool(database.string(), oneReader());
    pool.write().exec("CREATE TABLE items(value INTEGER)");
    {
        auto writer = pool.write();
        sp::Transaction tx(writer);
        EXPECT_TRUE(tx.active());
        EXPECT_FALSE(tx.nested());
        EXPECT_TRUE(writer.inTransaction());
        writer.exec("INSERT INTO items VALUES(1)");
        tx.commit();
        EXPECT_FALSE(tx.active());
        EXPECT_FALSE(writer.inTransaction());
        EXPECT_THROW(tx.commit(), sp::SqliteError);
    }
    {
        auto writer = pool.write();
        sp::Transaction tx(writer);
        writer.exec("INSERT INTO items VALUES(2)");
    }  // not committed
    {
        auto writer = pool.write();
        sp::Transaction tx(writer, sp::TransactionMode::Deferred);
        writer.exec("INSERT INTO items VALUES(3)");
        tx.rollback();
        EXPECT_FALSE(tx.active());
        EXPECT_FALSE(writer.inTransaction());
        EXPECT_NO_THROW(tx.rollback());
    }
    EXPECT_EQ(countRows(pool, "items"), 1U);
}

TEST(SqlitePool, NestedTransactionsUseSavepoints)
{
    TempDatabase database;
    sp::ConnectionPool pool(database.string(), oneReader());
    pool.write().exec("CREATE TABLE items(value INTEGER)");

    auto writer = pool.write();
    sp::Transaction outer(writer);
    writer.exec("INSERT INTO items VALUES(1)");
    {
        sp::Transaction inner(writer, sp::TransactionMode::Exclusive);  // mode ignored when nested
        EXPECT_TRUE(inner.nested());
        writer.exec("INSERT INTO items VALUES(2)");
    }  // rolls back to the savepoint only
    EXPECT_TRUE(writer.inTransaction());
    {
        sp::Transaction inner(writer);
        writer.exec("INSERT INTO items VALUES(3)");
        inner.commit();
    }
    EXPECT_THROW(writer.transaction([](sp::WriteConn &db) {
        db.exec("INSERT INTO items VALUES(4)");
        throw std::runtime_error("inner failure");
    }),
                 std::runtime_error);
    EXPECT_TRUE(writer.inTransaction());
    outer.commit();
    EXPECT_FALSE(writer.inTransaction());

    const auto rows = pool.read().query("SELECT value FROM items ORDER BY value");
    ASSERT_EQ(rows.size(), 2U);
    EXPECT_EQ(rows[0].at("value"), "1");
    EXPECT_EQ(rows[1].at("value"), "3");
}

TEST(SqlitePool, TransactionKeepsLeaseWhenWriteConnIsMoved)
{
    TempDatabase database;
    sp::ConnectionPool pool(database.string(), oneReader());
    pool.write().exec("CREATE TABLE items(value INTEGER)");

    std::optional<sp::Transaction> tx;
    {
        auto writer = pool.write();
        tx.emplace(writer);
        writer.exec("INSERT INTO items VALUES(1)");
    }  // WriteConn gone, the guard still holds the writer
    std::thread([&pool] { EXPECT_FALSE(pool.tryWrite().has_value()); }).join();
    tx->commit();
    tx.reset();
    EXPECT_TRUE(pool.tryWrite().has_value());
    EXPECT_EQ(countRows(pool, "items"), 1U);
}

TEST(SqlitePool, TransactionGuardSurvivesSqliteAutoRollback)
{
    TempDatabase database;
    ErrorLog errors;
    auto config = oneReader();
    config.onError = errors.handler();
    sp::ConnectionPool pool(database.string(), config);
    auto writer = pool.write();
    {
        sp::Transaction tx(writer);
        writer.exec("ROLLBACK");  // e.g. SQLite rolled back on SQLITE_FULL
        EXPECT_FALSE(writer.inTransaction());
    }  // destructor must not fail or report
    EXPECT_EQ(errors.size(), 0U) << errors.text();
}

#if defined(__GNUC__)
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif
TEST(SqlitePool, DeprecatedManualBeginCommitStillWorks)
{
    TempDatabase database;
    sp::ConnectionPool pool(database.string(), oneReader());
    auto writer = pool.write();
    writer.exec("CREATE TABLE items(value INTEGER)");
    writer.begin();
    writer.exec("INSERT INTO items VALUES(1)");
    writer.commit();
    writer.begin();
    writer.exec("INSERT INTO items VALUES(2)");
    writer.rollback();
    EXPECT_EQ(countRows(pool, "items"), 1U);
}
#if defined(__GNUC__)
#  pragma GCC diagnostic pop
#endif

// ---------------------------------------------------------------------------
// Acquisition

TEST(SqlitePool, ReentrantWriteThrowsInsteadOfDeadlocking)
{
    TempDatabase database;
    sp::ConnectionPool pool(database.string(), oneReader());
    auto writer = pool.write();
    try {
        pool.write();
        FAIL() << "re-entrant write() returned";
    } catch (const sp::SqliteError &error) {
        EXPECT_EQ(error.code(), SQLITE_MISUSE);
    }
    EXPECT_THROW(pool.write(std::chrono::milliseconds(10)), sp::SqliteError);
    EXPECT_FALSE(pool.tryWrite().has_value());
    // optimize() inside transaction() used to relock the writer mutex (UB).
    EXPECT_THROW(writer.transaction([&pool](sp::WriteConn &) { pool.optimize(); }), sp::SqliteError);
    EXPECT_FALSE(writer.inTransaction());
}

TEST(SqlitePool, TimedAndTryAcquisitionGiveUp)
{
    TempDatabase database;
    sp::ConnectionPool pool(database.string(), oneReader());

    {
        auto reader = pool.read();
        EXPECT_FALSE(pool.tryRead().has_value());
        const auto start = std::chrono::steady_clock::now();
        EXPECT_FALSE(pool.read(std::chrono::milliseconds(30)).has_value());
        EXPECT_GE(elapsedMs(start), 25);
    }
    EXPECT_TRUE(pool.tryRead().has_value());
    EXPECT_TRUE(pool.read(std::chrono::milliseconds(0)).has_value());

    auto writer = pool.write();
    std::thread([&pool] {
        EXPECT_FALSE(pool.tryWrite().has_value());
        const auto start = std::chrono::steady_clock::now();
        EXPECT_FALSE(pool.write(std::chrono::milliseconds(30)).has_value());
        EXPECT_GE(elapsedMs(start), 25);
    }).join();
}

TEST(SqlitePool, TimedWriteSucceedsWhenWriterIsReleased)
{
    TempDatabase database;
    sp::ConnectionPool pool(database.string(), oneReader());
    std::promise<void> held;
    std::promise<void> release;
    auto holder = std::async(std::launch::async, [&] {
        auto writer = pool.write();
        held.set_value();
        release.get_future().wait();
    });
    held.get_future().wait();
    auto waiter = std::async(std::launch::async, [&pool] {
        return pool.write(std::chrono::seconds(10)).has_value();
    });
    EXPECT_EQ(waiter.wait_for(std::chrono::milliseconds(30)), std::future_status::timeout);
    release.set_value();
    holder.get();
    EXPECT_TRUE(waiter.get());
}

TEST(SqlitePool, ManyWaitersAllGetASlot)
{
    TempDatabase database;
    sp::ConnectionPool pool(database.string(), oneReader());
    constexpr int kThreads = 16;
    std::atomic<int> served{0};
    std::vector<std::thread> threads;
    {
        auto reader = pool.read();
        for (int i = 0; i < kThreads; ++i) {
            threads.emplace_back([&pool, &served] {
                for (int j = 0; j < 20; ++j) {
                    if (pool.read(std::chrono::seconds(30))) {
                        ++served;
                    }
                }
            });
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    for (auto &thread : threads) {
        thread.join();
    }
    EXPECT_EQ(served.load(), kThreads * 20);
}

// ---------------------------------------------------------------------------
// Checkpoint

TEST(SqlitePool, PassiveCheckpointDoesNotWaitForReaders)
{
    TempDatabase database;
    auto config = oneReader();
    config.healthCheckIntervalMs = 0;
    config.walAutoCheckpointPages = 0;
    sp::ConnectionPool pool(database.string(), config);
    pool.write().exec("CREATE TABLE items(value INTEGER)");
    pool.write().exec("INSERT INTO items VALUES(1), (2), (3)");

    // The old checkpoint() waited for every read slot to be idle, so this
    // deadlocked when the caller held a reader.
    std::optional<sp::ReadConn> reader = pool.read();
    auto cursor = reader->prepare("SELECT value FROM items");
    ASSERT_TRUE(cursor.step());  // holds a read snapshot
    pool.write().exec("INSERT INTO items VALUES(4)");

    const auto start = std::chrono::steady_clock::now();
    const auto passive = pool.checkpoint();
    EXPECT_TRUE(passive.ok());
    EXPECT_GT(passive.walFrames, 0);
    EXPECT_LT(elapsedMs(start), 2000);

    // TRUNCATE must wait for the reader; it gives up with SQLITE_BUSY.
    const auto truncateStart = std::chrono::steady_clock::now();
    const auto truncate = pool.checkpoint(SQLITE_CHECKPOINT_TRUNCATE, std::chrono::milliseconds(50));
    EXPECT_TRUE(truncate.busy());
    EXPECT_GE(elapsedMs(truncateStart), 40);
    EXPECT_LT(elapsedMs(truncateStart), 4000);

    cursor = sp::Statement();
    reader.reset();
    const auto done = pool.checkpoint(SQLITE_CHECKPOINT_TRUNCATE, std::chrono::seconds(5));
    EXPECT_TRUE(done.ok());
    EXPECT_EQ(done.walFrames, 0);
}

TEST(SqlitePool, CheckpointTimesOutWhileWriterIsHeld)
{
    TempDatabase database;
    sp::ConnectionPool pool(database.string(), oneReader());
    auto writer = pool.write();
    std::thread([&pool] {
        const auto result = pool.checkpoint(SQLITE_CHECKPOINT_PASSIVE, std::chrono::milliseconds(20));
        EXPECT_TRUE(result.busy());
    }).join();
}

TEST(SqlitePool, BackgroundCheckpointKeepsWalBounded)
{
    TempDatabase database;
    auto config = oneReader();
    config.healthCheckIntervalMs = 0;
    config.walAutoCheckpointPages = 0;  // only the background checkpoint resets the WAL
    config.journalSizeLimit = 0;
    config.checkpointIntervalMs = 10;
    sp::ConnectionPool pool(database.string(), config);
    const std::string blob(4096, 'x');
    {
        auto writer = pool.write();
        writer.exec("CREATE TABLE items(value TEXT)");
        sp::Transaction tx(writer);
        auto insert = writer.prepare("INSERT INTO items VALUES(?)");
        for (int i = 0; i < 256; ++i) {
            insert.bind(1, blob).exec();
        }
        insert = sp::Statement();
        tx.commit();
    }
    const auto walPath = database.string() + "-wal";
    const auto grown = std::filesystem::file_size(walPath);
    ASSERT_GT(grown, 1024U * 1024U);

    // Once a background checkpoint has copied the WAL back, the next commit
    // restarts the WAL and truncates it to journal_size_limit.
    bool shrunk = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!shrunk && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        pool.write().exec("INSERT INTO items VALUES('y')");
        shrunk = std::filesystem::file_size(walPath) < grown / 4;
    }
    EXPECT_TRUE(shrunk);
}

// ---------------------------------------------------------------------------
// Configuration

TEST(SqlitePool, JournalModeMismatchIsReported)
{
    TempDatabase database;
    ErrorLog errors;
    auto config = oneReader();
    config.journalMode = "WALL";  // typo: SQLite keeps the current mode
    config.onError = errors.handler();
    sp::ConnectionPool pool(database.string(), config);
    EXPECT_EQ(errors.size(), 1U) << errors.text();
    EXPECT_NE(errors.text().find("journal_mode"), std::string::npos) << errors.text();
}

#ifndef NOVAINFRA_SQLITE_POOL_USE_SQLCIPHER
TEST(SqlitePool, EncryptionKeyWithoutSqlCipherRefusesToOpen)
{
    TempDatabase database;
    auto config = oneReader();
    config.encryptionKey = "secret";
    try {
        sp::ConnectionPool pool(database.string(), config);
        FAIL() << "opened an unencrypted database with a key";
    } catch (const sp::SqliteError &error) {
        EXPECT_EQ(error.code(), SQLITE_MISUSE);
        EXPECT_EQ(std::string(error.what()).find("secret"), std::string::npos);
    }
    EXPECT_FALSE(std::filesystem::exists(database.path()));
}
#else
TEST(SqlitePool, EncryptionKeyEncryptsAndWrongKeyFails)
{
    TempDatabase database;
    auto config = oneReader();
    config.healthCheckIntervalMs = 0;
    config.encryptionKey = "correct horse";
    {
        sp::ConnectionPool pool(database.string(), config);
        pool.write().exec("CREATE TABLE secrets(value TEXT)");
        pool.write().exec("INSERT INTO secrets VALUES('hidden')");
        EXPECT_EQ(countRows(pool, "secrets"), 1U);
    }
    {
        sp::ConnectionPool pool(database.string(), config);
        EXPECT_EQ(countRows(pool, "secrets"), 1U);
    }
    auto wrong = config;
    wrong.encryptionKey = "battery staple";
    try {
        sp::ConnectionPool pool(database.string(), wrong);
        FAIL() << "opened with the wrong key";
    } catch (const sp::SqliteError &error) {
        EXPECT_EQ(std::string(error.what()).find("battery"), std::string::npos);
    }
    auto none = config;
    none.encryptionKey.clear();
    EXPECT_THROW(
        {
            sp::ConnectionPool pool(database.string(), none);
            pool.read().query("SELECT * FROM secrets");
        },
        sp::SqliteError);
}
#endif

TEST(SqlitePool, StatementRecoversAfterFailedExecAndResetDoesNotRethrow)
{
    TempDatabase database;
    auto config = oneReader();
    config.healthCheckIntervalMs = 0;
    sp::ConnectionPool pool(database.string(), config);
    pool.write().exec("CREATE TABLE uniq(id INTEGER PRIMARY KEY)");

    auto writer = pool.write();
    auto insert = writer.prepare("INSERT INTO uniq VALUES(?)");
    insert.bind(1, 1).exec();

    // Constraint violation throws, but exec() must leave the statement reset and reusable.
    EXPECT_THROW(insert.bind(1, 1).exec(), sp::SqliteError);
    EXPECT_NO_THROW(insert.bind(1, 2).exec());

    // Direct step() error followed by explicit reset() must not rethrow the old error.
    insert.bind(1, 2);
    EXPECT_THROW(insert.step(), sp::SqliteError);
    EXPECT_NO_THROW(insert.reset());
    EXPECT_NO_THROW(insert.bind(1, 3).exec());

    EXPECT_EQ(countRows(pool, "uniq"), 3U);
}

TEST(SqlitePool, WriteAndReadFailFastWhenReplacementFailsWithoutBackgroundHealthCheck)
{
    TempDatabase database;
    std::atomic<bool> failOpen{false};
    auto config = oneReader();
    config.healthCheckIntervalMs = 0;
    config.onPostOpen = [&failOpen](sqlite3 *, bool) {
        if (failOpen.load()) {
            throw std::runtime_error("injected open failure");
        }
    };
    sp::ConnectionPool pool(database.string(), config);
    {
        auto reader = pool.read();
        ASSERT_EQ(sqlite3_set_authorizer(reader.handle(), DenyAllAuthorizer, nullptr), SQLITE_OK);
    }
    {
        auto writer = pool.write();
        ASSERT_EQ(sqlite3_set_authorizer(writer.handle(), DenyAllAuthorizer, nullptr), SQLITE_OK);
    }

    failOpen.store(true);
    const auto failed = pool.checkHealth();
    EXPECT_EQ(failed.failed, 2U);

    // Must throw instead of deadlocking forever.
    EXPECT_THROW(pool.read(), sp::SqliteError);
    EXPECT_THROW(pool.write(), sp::SqliteError);

    // Recovery via subsequent checkHealth() still works.
    failOpen.store(false);
    const auto recovered = pool.checkHealth();
    EXPECT_EQ(recovered.replaced, 2U);
    EXPECT_NO_THROW(pool.read().query("SELECT 1"));
    EXPECT_NO_THROW(pool.write().exec("CREATE TABLE ok(v INT)"));
}

TEST(SqlitePool, EmptySqlThrowsAndDefaultStatementColumnAccessorsAreSafe)
{
    TempDatabase database;
    auto config = oneReader();
    config.healthCheckIntervalMs = 0;
    sp::ConnectionPool pool(database.string(), config);

    EXPECT_THROW(pool.read().prepare(""), sp::SqliteError);
    EXPECT_THROW(pool.read().prepare("   -- comment only"), sp::SqliteError);
    EXPECT_THROW(pool.write().prepare(""), sp::SqliteError);

    sp::Statement empty;
    EXPECT_FALSE(empty.valid());
    EXPECT_EQ(empty.columnInt(0), 0);
    EXPECT_EQ(empty.columnInt64(0), 0);
    EXPECT_DOUBLE_EQ(empty.columnDouble(0), 0.0);
    EXPECT_TRUE(empty.columnText(0).empty());
    EXPECT_TRUE(empty.columnTextView(0).empty());
    EXPECT_TRUE(empty.columnNull(0));
    EXPECT_EQ(empty.columnCount(), 0);
    EXPECT_TRUE(empty.columnName(0).empty());
}

TEST(SqlitePool, OnPostOpenCanQueryHealthStatsDuringCheckHealthWithoutDeadlock)
{
    TempDatabase database;
    sp::ConnectionPool *poolPtr = nullptr;
    std::atomic<bool> queried{false};
    auto config = oneReader();
    config.healthCheckIntervalMs = 0;
    config.onPostOpen = [&](sqlite3 *, bool) {
        if (poolPtr) {
            (void)poolPtr->lastHealthCheck();
            (void)poolPtr->healthCheckTotals();
            queried.store(true);
        }
    };
    sp::ConnectionPool pool(database.string(), config);
    poolPtr = &pool;
    {
        auto reader = pool.read();
        ASSERT_EQ(sqlite3_set_authorizer(reader.handle(), DenyAllAuthorizer, nullptr), SQLITE_OK);
    }
    const auto result = pool.checkHealth();
    EXPECT_EQ(result.replaced, 1U);
    EXPECT_TRUE(queried.load());
}

}  // namespace
