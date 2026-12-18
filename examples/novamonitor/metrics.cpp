#include "metrics.h"

#include <chrono>
#include <cctype>
#include <cmath>
#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>

namespace novamonitor {
Sample parseMetrics(std::istream &load, std::istream &memory)
{
    Sample result;
    if (!(load >> result.load1 >> result.load5 >> result.load15) || !std::isfinite(result.load1) ||
        !std::isfinite(result.load5) || !std::isfinite(result.load15) || result.load1 < 0 ||
        result.load5 < 0 || result.load15 < 0)
        throw std::runtime_error("invalid /proc/loadavg");
    if (load.peek() != std::char_traits<char>::eof() && !std::isspace(load.peek()))
        throw std::runtime_error("invalid /proc/loadavg");
    bool totalSeen = false;
    bool availableSeen = false;
    std::string line;
    while (std::getline(memory, line)) {
        std::istringstream fields(line);
        std::string key;
        fields >> key;
        if (key != "MemTotal:" && key != "MemAvailable:")
            continue;
        std::int64_t kib = 0;
        std::string unit;
        if (!(fields >> kib >> unit) || unit != "kB" || kib < 0 ||
            kib > std::numeric_limits<std::int64_t>::max() / 1024)
            throw std::runtime_error("invalid memory field in /proc/meminfo");
        if (fields >> unit)
            throw std::runtime_error("unexpected data in /proc/meminfo");
        if (key == "MemTotal:") {
            if (totalSeen)
                throw std::runtime_error("duplicate MemTotal");
            result.memoryTotalBytes = kib * 1024;
            totalSeen = true;
        } else {
            if (availableSeen)
                throw std::runtime_error("duplicate MemAvailable");
            result.memoryAvailableBytes = kib * 1024;
            availableSeen = true;
        }
    }
    if (!totalSeen || !availableSeen || result.memoryTotalBytes == 0 ||
        result.memoryAvailableBytes > result.memoryTotalBytes)
        throw std::runtime_error("missing or inconsistent memory metrics");
    result.timestampMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::system_clock::now().time_since_epoch())
                             .count();
    return result;
}

Sample collectMetrics()
{
    std::ifstream load("/proc/loadavg");
    std::ifstream memory("/proc/meminfo");
    if (!load || !memory)
        throw std::runtime_error("cannot open host metrics in /proc");
    return parseMetrics(load, memory);
}
}  // namespace novamonitor
