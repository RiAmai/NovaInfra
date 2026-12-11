#include <novainfra/core/build_config.h>
#include <novainfra/core/circular_queue.h>
#include <novainfra/core/version.h>
#ifdef CONSUMER_LOGGER
#  include <novainfra/logger/factories/async_factory.h>
#  include <novainfra/logger/log.h>
#  include <novainfra/logger/logger.h>
#  include <novainfra/logger/macros.h>
#  include <novainfra/logger/sinks/console_sink.h>
#  include <memory>
#  include <mutex>
#  include <string>
#endif
#ifdef CONSUMER_CONFIG
#  include <novainfra/config/config.h>
#endif
#ifdef CONSUMER_THREADPOOL
#  include <novainfra/thread_pool/thread_pool.h>
#endif
#ifdef CONSUMER_SQLITEPOOL
#  include <novainfra/sqlite_pool/connection_pool.h>
#  include <filesystem>
#  include <unistd.h>
#endif
#ifdef CONSUMER_EVENTBUS
#  include <novainfra/event_bus/event_bus.h>
#endif
#ifdef CONSUMER_STATEMACHINE
#  include <novainfra/state_machine/runtime.h>
#  include <novainfra/state_machine/state_machine.h>
#endif

#include <cstring>

int main()
{
    // The generated version header must agree with the CMake package version.
    if (std::strcmp(NOVAINFRA_VERSION_STRING, EXPECTED_NOVAINFRA_VERSION) != 0 ||
        novainfra::core::majorVersion() != NOVAINFRA_VERSION_MAJOR)
        return 10;

    novainfra::CircularQueue<int> queue(1);
    queue.pushBack(7);
    if (queue.front() != 7)
        return 1;
#ifdef CONSUMER_LOGGER
    {
        auto sink = std::make_shared<novainfra::log::sinks::ConsoleOutSink<std::mutex>>();
        auto logger = std::make_shared<novainfra::log::Logger>("installed-consumer", sink);
        novainfra::log::setDefaultLogger(logger);
        const std::string format = "installed-consumer-{}";
        NOVAINFRA_LOGGER_INFO(logger, format, queue.front());
        NOVAINFRA_LOG_INFO(format, "global-ok");

        novainfra::log::setWorker(std::make_shared<novainfra::log::async::AsyncLogThreadPool>(8, 2));
        auto asyncLogger =
            novainfra::log::factories::createConsoleLoggerMt<novainfra::log::factories::AsyncFactory>(
                "installed-consumer-async");
        asyncLogger->info(format, "async-ok");
        novainfra::log::shutdown();
    }
#endif
#ifdef CONSUMER_CONFIG
    novainfra::config::Schema schema;
    schema.optional<int>("value", 7);
    auto loaded = novainfra::config::ConfigManager::load(std::move(schema));
    if (!loaded || loaded.value().snapshot().get<int>("value").value() != 7)
        return 2;
#endif
#ifdef CONSUMER_THREADPOOL
    novainfra::threadpool::ThreadPoolOptions options;
    options.workerCount = 1;
    options.queueCapacity = 8;
    novainfra::threadpool::ThreadPool pool(options);
    if (pool.submit([] { return 7; }).get() != 7)
        return 3;
#endif
#ifdef CONSUMER_EVENTBUS
    novainfra::eventbus::EventBus bus;
    int received = 0;
    auto subscription = bus.subscribe<int>([&](int value) { received = value; });
    bus.publish(7);
    if (received != 7)
        return 4;
#endif
#ifdef CONSUMER_SQLITEPOOL
    const auto path =
        std::filesystem::temp_directory_path() / ("novainfra-installed-" + std::to_string(getpid()) + ".db");
    {
        novainfra::sqlitepool::PoolOptions config;
        config.readConnections = 1;
        novainfra::sqlitepool::ConnectionPool db(path.string(), config);
        if (db.read().query("SELECT 7 AS value")[0].at("value") != "7")
            return 5;
    }
    std::filesystem::remove(path);
    std::filesystem::remove(path.string() + "-wal");
    std::filesystem::remove(path.string() + "-shm");
#endif
    return 0;
}
