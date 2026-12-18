#include "settings.h"

namespace novamonitor {
novainfra::config::Schema schema()
{
    novainfra::config::Schema result;
    result.optional<int>("sampling.interval_ms", 5000, {100, 3600000, {}, {}, {}});
    result.optional<int>("storage.retention_days", 7, {1, 3650, {}, {}, {}});
    result.optional<std::string>("storage.path", "novamonitor.db", {{}, {}, 1, {}, {}}, false,
                                 [](const auto &value) -> std::optional<std::string> {
                                     const auto &path = std::get<std::string>(value.storage());
                                     if (path == ":memory:" || path.rfind("file:", 0) == 0 ||
                                         path.find('\0') != std::string::npos)
                                         return "expected a persistent filesystem path";
                                     return {};
                                 });
    result.optional<int>("executor.workers", 2, {1, 32, {}, {}, {}});
    result.optional<int>("executor.capacity", 16, {1, 1024, {}, {}, {}});
    novainfra::config::FieldConstraints levels;
    levels.allowed = {"debug", "info", "warn", "error"};
    result.optional<std::string>("logging.level", "info", levels);
    return result;
}

Settings settings(const novainfra::config::Snapshot &snapshot)
{
    const auto level = snapshot.get<std::string>("logging.level").value();
    return {snapshot.get<int>("sampling.interval_ms").value(),
            snapshot.get<int>("storage.retention_days").value(),
            snapshot.get<std::string>("storage.path").value(),
            snapshot.get<int>("executor.workers").value(),
            snapshot.get<int>("executor.capacity").value(),
            level == "debug"   ? novainfra::log::Level::Debug
            : level == "warn"  ? novainfra::log::Level::Warn
            : level == "error" ? novainfra::log::Level::Error
                               : novainfra::log::Level::Info};
}
}  // namespace novamonitor
