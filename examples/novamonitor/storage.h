#pragma once

#include "metrics.h"
#include <novainfra/sqlite_pool/connection_pool.h>
#include <novainfra/logger/logger.h>
#include <atomic>
#include <chrono>

namespace novamonitor {
struct Measurement {
    Sample sample;
    std::chrono::steady_clock::time_point queuedAt = std::chrono::steady_clock::now();
};

// One EventBus channel serializes writes. Only healthy is read before the channel drains.
class Storage
{
public:
    Storage(const std::string &path, int retentionDays, novainfra::log::Logger &logger);
    void write(const Measurement &measurement);
    void setRetentionDays(int days) { retentionDays_.store(days, std::memory_order_relaxed); }

    std::atomic<bool> healthy{true};
    std::uint64_t committed = 0;
    std::uint64_t writeFailures = 0;
    std::uint64_t cleanupFailures = 0;
    std::uint64_t deleted = 0;

private:
    novainfra::log::Logger &logger_;
    novainfra::sqlitepool::ConnectionPool database_;
    std::chrono::steady_clock::time_point nextCleanup_{};
    int lastRetentionDays_ = 0;
    std::atomic<int> retentionDays_;
};
}  // namespace novamonitor
