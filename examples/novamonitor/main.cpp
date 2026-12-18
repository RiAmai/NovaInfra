#include "storage.h"
#include "settings.h"

#include <novainfra/core/build_config.h>
#include <novainfra/event_bus/event_bus.h>
#include <novainfra/logger/log.h>
#include <novainfra/state_machine/state_machine.h>
#include <novainfra/thread_pool/thread_pool.h>

#ifdef NOVAINFRA_NO_EXCEPTIONS
#  error NovaMonitor requires a NovaInfra build with exceptions enabled
#endif

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <iostream>
#include <pthread.h>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace std::chrono_literals;
namespace sm = novainfra::statemachine;
struct Starting {
};
struct Running {
};
struct Degraded {
};
struct Stopped {
};
struct Start {
};
struct Failed {
};
struct Recovered {
};
struct Stop {
};
struct Lifecycle {
    auto operator()() const
    {
        using namespace novainfra::statemachine;
        return make_transition_table(*state<Starting> + event<Start> = state<Running>,
                                     state<Running> + event<Failed> = state<Degraded>,
                                     state<Degraded> + event<Recovered> = state<Running>,
                                     state<Running> + event<Stop> = state<Stopped>,
                                     state<Degraded> + event<Stop> = state<Stopped>);
    }
};

// All threads inherit this mask. Only the main thread consumes termination signals.
// No allocation, locking or library calls occur in an asynchronous signal handler.
class TerminationSignals
{
public:
    TerminationSignals()
    {
        sigemptyset(&signals_);
        sigaddset(&signals_, SIGINT);
        sigaddset(&signals_, SIGTERM);
        if (pthread_sigmask(SIG_BLOCK, &signals_, nullptr) != 0)
            throw std::runtime_error("cannot block termination signals");
    }
    bool wait(std::chrono::milliseconds duration) const
    {
        const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(duration);
        const auto nanos = std::chrono::duration_cast<std::chrono::nanoseconds>(duration - seconds);
        const timespec timeout{static_cast<time_t>(seconds.count()), static_cast<long>(nanos.count())};
        const int result = sigtimedwait(&signals_, nullptr, &timeout);
        if (result == SIGINT || result == SIGTERM)
            return true;
        if (result < 0 && errno != EAGAIN && errno != EINTR)
            throw std::runtime_error("cannot wait for termination signal");
        return false;
    }

private:
    sigset_t signals_{};
};

using Clock = std::chrono::steady_clock;
namespace eb = novainfra::eventbus;

struct Sampler {
    std::uint64_t collected = 0;
    std::uint64_t collectionFailures = 0;
    std::uint64_t rejected = 0;

    bool publish(eb::EventBus &bus, novainfra::log::Logger &logger)
    {
        novamonitor::Sample sample;
        try {
            sample = novamonitor::collectMetrics();
        } catch (const std::exception &error) {
            ++collectionFailures;
            logger.error("collection failed: {}", error.what());
            return false;
        }
        ++collected;
        const auto status = bus.tryPublishAsync(novamonitor::Measurement{sample});
        if (status == eb::AsyncPublishStatus::ACCEPTED)
            return true;
        ++rejected;
        logger.warn("sample rejected: {}", status == eb::AsyncPublishStatus::QUEUE_FULL ? "queue full"
                                           : status == eb::AsyncPublishStatus::EXECUTOR_REJECTED
                                               ? "executor rejected"
                                               : "bus unavailable");
        return false;
    }
};

struct Options {
    bool once = false;
    bool check = false;
    bool help = false;
    std::string path;
    std::vector<const char *> overrides;
};

Options parseOptions(int argc, const char **argv)
{
    Options options;
    options.overrides.push_back(argv[0]);
    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--help") {
            options.help = true;
            return options;
        }
        if (argument == "--once")
            options.once = true;
        else if (argument == "--check-config")
            options.check = true;
        else if ((argument == "--config" || argument == "--set") && i + 1 < argc) {
            if (argument == "--config") {
                if (!options.path.empty() || !argv[i + 1][0] || std::string(argv[i + 1]).rfind("--", 0) == 0)
                    throw std::runtime_error("expected one --config FILE");
                options.path = argv[++i];
            } else {
                options.overrides.push_back(argv[i]);
                options.overrides.push_back(argv[++i]);
            }
        } else
            throw std::runtime_error("unknown option or missing value: " + argument);
    }
    if (options.once && options.check)
        throw std::runtime_error("choose either --once or --check-config");
    return options;
}

int run(const Options &options)
{
    if (options.help) {
        std::cout << "Usage: novamonitor [--config FILE] [--once | --check-config] [--set KEY=VALUE]\n"
                     "Defaults: sample every 5000 ms, keep 7 days, write ./novamonitor.db\n"
                     "Environment prefix: NOVAMONITOR_ (nested keys use __).\n";
        return 0;
    }
    const auto &overrides = options.overrides;
    std::vector<novainfra::config::FileSpec> files;
    if (!options.path.empty())
        files.push_back({options.path, true});
    auto loaded =
        novainfra::config::ConfigManager::load(novamonitor::schema(), std::move(files), "NOVAMONITOR_",
                                               static_cast<int>(overrides.size()), overrides.data());
    if (!loaded)
        throw std::runtime_error(loaded.error().message());
    // The watcher captures this flag. Keep it alive until ConfigManager joins the thread.
    std::atomic<bool> changed{false};
    auto configuration = std::move(loaded.value());
    const auto readSettings = [&configuration] {
        auto snapshot = configuration.snapshot();
        for (const auto &warning : snapshot.warnings())
            std::cerr << warning.source << ": " << warning.message << '\n';
        return snapshot;
    };
    if (options.check) {
        std::cout << "configuration valid\n" << readSettings().dump(false) << '\n';
        return 0;
    }
    TerminationSignals signals;
    auto logger = novainfra::log::factories::createConsoleLoggerMt("novamonitor");
    logger->setFlushLevel(novainfra::log::Level::Debug);
    const bool watch = !options.once && !options.path.empty();
    if (watch) {
        auto watching = configuration.startWatching({200ms, 100ms}, [logger, &changed](const auto &,
                                                                                       const auto *error) {
            if (error)
                logger->error("configuration reload failed, keeping active settings: {}", error->message());
            else
                changed = true;
        });
        if (!watching)
            throw std::runtime_error(watching.error().message());
        // Cover changes between load() and the watcher's first file snapshot.
        auto synchronized = configuration.reload();
        if (!synchronized)
            logger->error("initial configuration reload failed, keeping loaded settings: {}",
                          synchronized.error().message());
    }
    const auto initial = novamonitor::settings(readSettings());
    logger->setLevel(initial.level);
    novamonitor::Storage storage(initial.database, initial.retentionDays, *logger);
    Sampler sampler;
    // Declare the pool before the bus so shutdown and destruction retain a live executor.
    novainfra::threadpool::ThreadPool pool(
        {static_cast<std::size_t>(initial.workers), static_cast<std::size_t>(initial.capacity), {}, {}});
    novainfra::eventbus::EventBusOptions busOptions;
    busOptions.queueCapacity = static_cast<std::size_t>(initial.capacity);
    busOptions.executor = [&pool](auto task) { return pool.tryPost(std::move(task)); };
    novainfra::eventbus::EventBus bus(busOptions);
    auto subscription = bus.subscribe<novamonitor::Measurement>(
        [&storage](const auto &measurement) { storage.write(measurement); });

    sm::StateMachine<Lifecycle> lifecycle;
    lifecycle.process_event(Start{});
    auto interval = std::chrono::milliseconds(initial.intervalMs);
    auto nextSample = Clock::now();
    bool samplingHealthy = true;
    int result = 0;
    logger->info("running database={} interval_ms={} retention_days={}", initial.database, initial.intervalMs,
                 initial.retentionDays);
    try {
        while (!lifecycle.is(sm::state<Stopped>)) {
            if (watch && !configuration.watching()) {
                if (auto error = configuration.watchFailure())
                    std::rethrow_exception(error);
                throw std::runtime_error("configuration watcher stopped unexpectedly");
            }
            if (!pool.healthy())
                throw std::runtime_error("executor worker failed");
            if (changed.exchange(false)) {
                const auto desired = novamonitor::settings(configuration.snapshot());
                if (desired.database != initial.database || desired.workers != initial.workers ||
                    desired.capacity != initial.capacity)
                    logger->warn("storage.path and executor settings require restart, active database={} "
                                 "workers={} capacity={}",
                                 initial.database, initial.workers, initial.capacity);
                if (interval.count() != desired.intervalMs)
                    nextSample = Clock::now();
                interval = std::chrono::milliseconds(desired.intervalMs);
                storage.setRetentionDays(desired.retentionDays);
                logger->setLevel(desired.level);
                logger->info("configuration applied interval_ms={} retention_days={}", interval.count(),
                             desired.retentionDays);
            }
            if (Clock::now() >= nextSample) {
                samplingHealthy = sampler.publish(bus, *logger);
                nextSample = Clock::now() + interval;
            }
            if (!samplingHealthy || !storage.healthy) {
                if (lifecycle.process_event(Failed{}))
                    logger->warn("state=degraded");
            } else if (lifecycle.process_event(Recovered{})) {
                logger->info("state=running");
            }
            // Bound reload latency while waiting for a signal, even with a long sampling period.
            const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(nextSample - Clock::now());
            if (options.once || signals.wait(std::clamp(remaining, 0ms, 100ms)))
                lifecycle.process_event(Stop{});
        }
    } catch (const std::exception &error) {
        logger->error("stopping after failure: {}", error.what());
        result = 1;
    }
    configuration.stopWatching();
    bus.shutdown(eb::ShutdownMode::DRAIN);
    pool.shutdown();
    const auto stats = bus.stats();
    logger->flush();
    std::cout << "summary collected=" << sampler.collected
              << " collection_failed=" << sampler.collectionFailures << " accepted=" << stats.accepted
              << " rejected=" << sampler.rejected << " committed=" << storage.committed
              << " write_failed=" << storage.writeFailures << " dropped=" << stats.dropped
              << " callback_failed=" << stats.failed << " deleted=" << storage.deleted
              << " cleanup_failed=" << storage.cleanupFailures << '\n';
    if (sampler.collected != stats.accepted + sampler.rejected ||
        stats.accepted != storage.committed + storage.writeFailures + stats.dropped || stats.failed != 0 ||
        stats.dropped != 0 || (options.once && storage.committed != 1))
        result = 1;
    return result;
}
}  // namespace

int main(int argc, const char **argv)
{
    try {
        return run(parseOptions(argc, argv));
    } catch (const std::exception &error) {
        std::cerr << "novamonitor: " << error.what() << '\n';
        return 1;
    }
}
