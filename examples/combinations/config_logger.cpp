#include "temp_directory.h"
#include <novainfra/config/config.h>
#include <novainfra/logger/log.h>
#include <fstream>

int main()
{
    TempDirectory temp;
    const auto path = temp.path / "example.toml";
    auto logger = novainfra::log::factories::createConsoleLoggerMt("configuration");
    novainfra::config::Schema schema;
    novainfra::config::FieldConstraints levels;
    levels.allowed = {"info", "debug"};
    schema.optional<std::string>("level", "info", levels);
    std::ofstream(path) << "level = 'info'\n";
    const novainfra::config::FileSpec file{path, true};
    auto loaded = novainfra::config::ConfigManager::load(std::move(schema), {file});
    if (!loaded)
        return 1;
    auto manager = std::move(loaded.value());
    // Explicit reload keeps this example finite. A watcher uses the same snapshots.
    std::ofstream(path) << "level = 'debug'\n";
    if (!manager.reload())
        return 2;
    if (manager.snapshot().get<std::string>("level").value() == "debug")
        logger->setLevel(novainfra::log::Level::Debug);
    logger->debug("updated log level");
    std::ofstream(path) << "level = 'invalid'\n";
    if (manager.reload() || manager.snapshot().get<std::string>("level").value() != "debug")
        return 3;
    logger->info("invalid reload preserved the active configuration");
}
