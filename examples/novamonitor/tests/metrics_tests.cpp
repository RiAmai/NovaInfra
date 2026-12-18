#include "metrics.h"
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>

int main()
{
    std::istringstream load("0.25 1.5 2.0 1/20 42");
    std::istringstream memory("Other: 1 kB\nMemAvailable: 50 kB\nMemTotal: 100 kB\n");
    const auto sample = novamonitor::parseMetrics(load, memory);
    if (sample.load1 != 0.25 || sample.load5 != 1.5 || sample.load15 != 2.0 ||
        sample.memoryTotalBytes != 102400 || sample.memoryAvailableBytes != 51200 || sample.timestampMs <= 0)
        return 1;
    for (const auto &bad :
         {"MemTotal: 100 kB\n", "MemTotal: 100 kB\nMemAvailable: 101 kB\n",
          "MemTotal: -1 kB\nMemAvailable: 0 kB\n", "MemTotal: 9223372036854775807 kB\nMemAvailable: 0 kB\n",
          "MemTotal: 100 kB\nMemAvailable: 1 MB\n", "MemTotal: 1 kB\nMemTotal: 1 kB\nMemAvailable: 0 kB\n"}) {
        std::istringstream validLoad("1 2 3");
        std::istringstream invalidMemory(bad);
        try {
            novamonitor::parseMetrics(validLoad, invalidMemory);
            return 2;
        } catch (const std::runtime_error &) {
        }
    }
    for (const auto &bad : {"", "-1 2 3", "nan 2 3", "1 2", "1 2 3x"}) {
        std::istringstream invalidLoad(bad);
        std::istringstream validMemory("MemTotal: 100 kB\nMemAvailable: 10 kB\n");
        try {
            novamonitor::parseMetrics(invalidLoad, validMemory);
            return 3;
        } catch (const std::runtime_error &) {
        }
    }
    std::cout << "metric parser scenarios passed\n";
}
