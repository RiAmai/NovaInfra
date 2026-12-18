#include "temp_directory.h"
#include <novainfra/sqlite_pool/connection_pool.h>
#include <novainfra/thread_pool/thread_pool.h>
#include <iostream>

int main()
{
    TempDirectory temp;
    novainfra::sqlitepool::PoolOptions options;
    options.readConnections = 1;
    novainfra::sqlitepool::ConnectionPool db((temp.path / "samples.db").string(), options);
    db.write().exec("CREATE TABLE samples(value INTEGER NOT NULL)");
    novainfra::threadpool::ThreadPool pool({1, 8, {}, {}});
    auto result = pool.submit([&db] {
        auto writer = db.write(std::chrono::milliseconds(100));
        if (!writer)
            throw std::runtime_error("writer acquisition timed out");
        writer->transaction([](auto &tx) { tx.exec("INSERT INTO samples VALUES(42)"); });
    });
    result.get();  // Propagate task errors to the calling thread.
    pool.shutdown();
    const auto rows = db.read().query("SELECT value FROM samples");
    std::cout << "persisted=" << rows.size() << '\n';
    return rows.size() == 1 && rows.front().at("value") == "42" ? 0 : 1;
}
