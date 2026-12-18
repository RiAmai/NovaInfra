#pragma once

#include <cstdint>
#include <istream>

namespace novamonitor {
struct Sample {
    std::int64_t timestampMs = 0;
    double load1 = 0;
    double load5 = 0;
    double load15 = 0;
    std::int64_t memoryTotalBytes = 0;
    std::int64_t memoryAvailableBytes = 0;
};
Sample parseMetrics(std::istream &load, std::istream &memory);
Sample collectMetrics();
}  // namespace novamonitor
