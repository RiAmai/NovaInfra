#pragma once

#include <novainfra/logger/export.h>

#include <novainfra/logger/async/async_log_thread_pool.h>
#include <novainfra/logger/async/types.h>
#include <novainfra/logger/logger.h>

#include <atomic>
#include <functional>
#include <memory>
#include <vector>

NOVAINFRA_NAMESPACE_BEGIN
namespace log::async {

// AsyncLogger must be managed by std::shared_ptr so queued messages can keep it alive.
// Explicit flush requests are reliably enqueued but do not wait for the backend flush to finish.
class NOVAINFRA_LOGGER_API AsyncLogger NOVAINFRA_FINAL : public std::enable_shared_from_this<AsyncLogger>,
                                                       public Logger
{
    friend class AsyncLogThreadPool;

public:
    template <typename It>
    AsyncLogger(std::string name, It begin, It end, std::weak_ptr<AsyncLogThreadPool> worker,
                AsyncOverflowPolicy overflowPolicy = AsyncOverflowPolicy::BLOCK)
        : Logger(std::move(name), begin, end), worker_(std::move(worker)),
          overflowPolicy_(validateOverflowPolicy(overflowPolicy))
    {
        if (auto locked = worker_.lock()) {
            workersStopped_ = locked->workersStoppedFlag();
        }
        validateThreadSafeSinks();
    }

    AsyncLogger(std::string name, sinks::SinkInitList sinksList, std::weak_ptr<AsyncLogThreadPool> worker,
                AsyncOverflowPolicy overflowPolicy = AsyncOverflowPolicy::BLOCK);

    AsyncLogger(std::string name, sinks::SinkPtr singleSink, std::weak_ptr<AsyncLogThreadPool> worker,
                AsyncOverflowPolicy overflowPolicy = AsyncOverflowPolicy::BLOCK);
    AsyncLogger(const AsyncLogger &other);
    ~AsyncLogger() NOVAINFRA_NOEXCEPT NOVAINFRA_OVERRIDE;

    std::shared_ptr<Logger> clone(std::string name) NOVAINFRA_OVERRIDE;

    // Queued as a control message: the worker applies it after the messages
    // logged before this call, so sinks are never reconfigured while the
    // worker is writing to them. Returns without waiting.
    void setFormatter(std::unique_ptr<formatters::IFormatter> formatter) NOVAINFRA_OVERRIDE;

    // Run `update` on the worker thread, ordered like setFormatter(). Use it
    // for any sink change (setPattern, setLevel on a sink, rotating-sink
    // limits, ...) instead of touching sinks shared with the worker directly.
    void configureSinks(std::function<void(const std::vector<sinks::SinkPtr> &)> update);

protected:
    void sinkIt(const detail::LogMsg &msg) NOVAINFRA_OVERRIDE;
    void _flush() NOVAINFRA_OVERRIDE;
    void backendSinkIt(const detail::LogMsg &incomingLogMsg);
    void backendFlush();
    void backendFlushNoexcept() NOVAINFRA_NOEXCEPT;
    void postControl(detail::AsyncControl work);
    using Logger::errHandler;

private:
    static AsyncOverflowPolicy validateOverflowPolicy(AsyncOverflowPolicy policy);
    void validateThreadSafeSinks() const;

    std::weak_ptr<AsyncLogThreadPool> worker_;
    std::shared_ptr<const std::atomic<bool>> workersStopped_;
    AsyncOverflowPolicy overflowPolicy_;
    std::atomic<bool> workerRegistered_{false};
};
}  // namespace log::async
NOVAINFRA_NAMESPACE_END
