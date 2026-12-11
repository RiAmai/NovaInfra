#pragma once

#include <novainfra/logger/types.h>

#include <novainfra/logger/export.h>
#include <novainfra/core/macros.h>
#include <novainfra/core/namespace.h>

#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

NOVAINFRA_NAMESPACE_BEGIN
namespace log {

class Logger;
namespace async {
class AsyncLogThreadPool;
}
namespace formatters {
class IFormatter;
}

/**
 * @brief Process-wide logger registry (function-local static singleton).
 *
 * After the singleton has been destroyed during static destruction,
 * defaultLogger(), worker(), findLogger(), applyAll() and flushAll() keep
 * working as no-ops (a sink-less default logger, no worker, no loggers), so
 * code in later static destructors may still log. Other members must not be
 * called at that point.
 */
class NOVAINFRA_LOGGER_API Registry
{
public:
    using LogLevels = std::unordered_map<std::string, Level>;
    using Loggers = std::unordered_map<std::string, std::shared_ptr<Logger>>;

    NOVAINFRA_DISABLE_COPY_MOVE(Registry)

    static Registry &instance()
    {
        static Registry registry;
        return registry;
    }

    void registerLogger(std::shared_ptr<Logger> newLogger);
    void registerOrReplaceLogger(std::shared_ptr<Logger> newLogger);
    void initLogger(std::shared_ptr<Logger> newLogger);

    void setDefaultLogger(std::shared_ptr<Logger> newDefaultLogger);
    // Never null. After the Registry singleton has been destroyed (static
    // destruction), returns a logger without sinks whose level is Off.
    std::shared_ptr<Logger> defaultLogger() const NOVAINFRA_NOEXCEPT;
    std::shared_ptr<Logger> findLogger(const std::string &name) const;

    void setLevel(Level level);
    void setLevels(LogLevels levels, const Level *globalLevel = nullptr);
    void setFlushLevel(Level level);
    void setFormatter(std::unique_ptr<formatters::IFormatter> formatter);
    void setErrHandler(ErrHandler handler);
    void enableBacktrace(std::size_t messageCount);
    void disableBacktrace();

    // Replace the async worker. Existing AsyncLoggers stay bound to the worker
    // they were created with; replacing a running worker is rarely what you want.
    void setWorker(std::shared_ptr<async::AsyncLogThreadPool> worker);
    // Install `worker` only if none is configured. Returns false otherwise.
    bool setWorkerIfAbsent(std::shared_ptr<async::AsyncLogThreadPool> worker);
    std::shared_ptr<async::AsyncLogThreadPool> worker() const NOVAINFRA_NOEXCEPT;

    void setAutoRegistration(bool on);
    void applyAll(const std::function<void(std::shared_ptr<Logger>)> &func);
    void flushAll();

    void dropLogger(const std::string &name);
    void dropAll();

    // Drain the registry-owned worker, reset global configuration, and install a fresh default logger.
    void shutdown();

private:
    struct ConfigSnapshot {
        Level level;
        Level flushLevel;
        std::shared_ptr<formatters::IFormatter> formatter;
        std::shared_ptr<const ErrHandler> errHandler;
        std::size_t backtraceMsgNum;
    };

    Registry();
    ~Registry();

    static void validateLogger(const std::shared_ptr<Logger> &logger);
    static std::shared_ptr<Logger> makeDefaultLogger();

    ConfigSnapshot configSnapshotLocked(const std::string &loggerName) const;
    std::vector<std::shared_ptr<Logger>> loggerSnapshotLocked() const;
    static void applyConfig(const std::shared_ptr<Logger> &logger, const ConfigSnapshot &config);

    Loggers loggers_;
    LogLevels logLevels_;

    // Access this shared_ptr only through std::atomic_load/store/exchange free functions.
    std::shared_ptr<Logger> defaultLogger_;
    std::shared_ptr<formatters::IFormatter> formatter_;
    std::shared_ptr<const ErrHandler> errHandler_;
    std::shared_ptr<async::AsyncLogThreadPool> worker_;

    Level globalLogLevel_{Level::Info};
    Level globalFlushLevel_{Level::Off};
    bool autoRegistration_{true};

    std::size_t backtraceMsgNum_{0};

    // Serializes Registry write operations while allowing external Logger/Sink code
    // to run without holding the state mutex.
    mutable std::mutex updateMutex_;
    mutable std::mutex mutex_;
};

}  // namespace log
NOVAINFRA_NAMESPACE_END
