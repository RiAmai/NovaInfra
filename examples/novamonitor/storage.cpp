#include "storage.h"
#include <optional>
#include <stdexcept>

namespace novamonitor {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

namespace {
novainfra::sqlitepool::PoolOptions databaseOptions(novainfra::log::Logger &logger)
{
    novainfra::sqlitepool::PoolOptions options;
    options.readConnections = 1;
    options.pageCacheSize = -512;
    options.busyTimeoutMs = 250;
    options.journalSizeLimit = 4 * 1024 * 1024;
    options.onError = [&logger](int code, const auto &message) {
        logger.error("SQLite {}: {}", code, message);
    };
    return options;
}
}

Storage::Storage(const std::string &path, int retentionDays, novainfra::log::Logger &logger)
    : logger_(logger), database_(path, databaseOptions(logger)), retentionDays_(retentionDays)
{
    auto writer = database_.write();
    writer.exec("CREATE TABLE IF NOT EXISTS samples("
                "id INTEGER PRIMARY KEY, timestamp_ms INTEGER NOT NULL,"
                "load1 REAL NOT NULL, load5 REAL NOT NULL, load15 REAL NOT NULL,"
                "memory_total_bytes INTEGER NOT NULL, memory_available_bytes INTEGER NOT NULL)");
    writer.exec("CREATE INDEX IF NOT EXISTS samples_timestamp ON samples(timestamp_ms)");
}

void Storage::write(const Measurement &measurement)
{
    const auto &sample = measurement.sample;
    std::optional<novainfra::sqlitepool::WriteConn> writer;
    try {
        writer = database_.write(250ms);
        if (!writer)
            throw std::runtime_error("writer acquisition timed out");
        // SQLite commits this single statement independently of retention maintenance.
        auto insert = writer->prepare("INSERT INTO samples(timestamp_ms,load1,load5,load15,"
                                      "memory_total_bytes,memory_available_bytes) VALUES(?,?,?,?,?,?)");
        insert.bind(1, sample.timestampMs)
            .bind(2, sample.load1)
            .bind(3, sample.load5)
            .bind(4, sample.load15)
            .bind(5, sample.memoryTotalBytes)
            .bind(6, sample.memoryAvailableBytes)
            .exec();
        if (sqlite3_changes(writer->handle()) != 1)
            throw std::runtime_error("insert affected no rows");
    } catch (const std::exception &error) {
        ++writeFailures;
        healthy = false;
        logger_.error("write failed, sample lost: {}", error.what());
        return;
    }
    ++committed;
    healthy = true;
    auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - measurement.queuedAt);
    logger_.debug("committed timestamp_ms={} latency_us={}", sample.timestampMs, elapsed.count());

    const int retentionDays = retentionDays_.load(std::memory_order_relaxed);
    if (Clock::now() < nextCleanup_ && lastRetentionDays_ == retentionDays)
        return;
    lastRetentionDays_ = retentionDays;
    nextCleanup_ = Clock::now() + 60s;
    try {
        auto cleanup = writer->prepare(
            "DELETE FROM samples WHERE id IN "
            "(SELECT id FROM samples WHERE timestamp_ms < ? ORDER BY timestamp_ms LIMIT 1000)");
        const std::int64_t cutoff = sample.timestampMs - static_cast<std::int64_t>(retentionDays) * 86400000;
        cleanup.bind(1, cutoff).exec();
        const int count = sqlite3_changes(writer->handle());
        deleted += static_cast<std::uint64_t>(count);
        if (count == 1000)
            nextCleanup_ = Clock::now();
    } catch (const std::exception &error) {
        ++cleanupFailures;
        logger_.error("retention cleanup failed: {}", error.what());
    }
}
}  // namespace novamonitor
