#pragma once

#include <novainfra/config/config.h>
#include <novainfra/logger/types.h>
#include <string>

namespace novamonitor {
struct Settings {
    int intervalMs;
    int retentionDays;
    std::string database;
    int workers;
    int capacity;
    novainfra::log::Level level;
};
novainfra::config::Schema schema();
Settings settings(const novainfra::config::Snapshot &snapshot);
}  // namespace novamonitor
