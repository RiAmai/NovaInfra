#pragma once

#include <novainfra/logger/async/types.h>
#include <novainfra/logger/detail/async_log_msg.h>
#include <novainfra/logger/registry.h>

#include <novainfra/logger/export.h>
#include <novainfra/core/mpmc_blocking_queue.h>
#include <novainfra/core/namespace.h>

#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

NOVAINFRA_NAMESPACE_BEGIN
namespace log::async {

class AsyncLogger;

class NOVAINFRA_LOGGER_API AsyncLogThreadPool
{
public:
    using Callback = std::function<void()>;

    AsyncLogThreadPool(std::size_t queueMaxItems, std::size_t threadMaxNum, Callback onStartFunc,
                       Callback onStopFunc);
    AsyncLogThreadPool(std::size_t queueMaxItems, std::size_t threadMaxNum, Callback onStartFunc);
    AsyncLogThreadPool(std::size_t queueMaxItems, std::size_t threadMaxNum);

    ~AsyncLogThreadPool() NOVAINFRA_NOEXCEPT;

    NOVAINFRA_DISABLE_COPY_MOVE(AsyncLogThreadPool)

    std::size_t overrunCounter();
    void resetOverrunCounter();
    // Messages dropped by DISCARD_NEW, and messages logged from a worker thread
    // while the queue was full (a worker never blocks on its own queue).
    std::size_t discardCounter() const;
    void resetDiscardCounter();
    std::size_t queueSize();
    std::size_t threadCount() const NOVAINFRA_NOEXCEPT { return workerPool_.size(); }

private:
    friend class AsyncLogger;

    using QueueType = MpmcBlockingQueue<detail::AsyncLogMsg>;

    struct WorkerContext {
        AsyncLogThreadPool *pool = nullptr;
        bool isFlushing = false;
        std::vector<std::shared_ptr<AsyncLogger>> pendingFlushLoggers;
        // Control messages posted from this worker, run after the current message.
        std::vector<std::pair<std::shared_ptr<AsyncLogger>, detail::AsyncControl>> pendingControls;
    };

    void postLog(std::shared_ptr<AsyncLogger> &&logger, const detail::LogMsg &msg,
                 AsyncOverflowPolicy policy);
    void postFlush(std::shared_ptr<AsyncLogger> &&logger);
    void postControl(std::shared_ptr<AsyncLogger> &&logger, detail::AsyncControl &&work);
    std::shared_ptr<const std::atomic<bool>> workersStoppedFlag() const NOVAINFRA_NOEXCEPT
    {
        return workersStopped_;
    }
    bool onWorkerThread() const NOVAINFRA_NOEXCEPT;
    void runControl(AsyncLogger &logger, const detail::AsyncControl &work) NOVAINFRA_NOEXCEPT;
    void postAsyncMsg(detail::AsyncLogMsg &&newMsg, AsyncOverflowPolicy policy);
    void workerLoop() NOVAINFRA_NOEXCEPT;
    bool processNextMsg(WorkerContext &context);
    void flushPendingLoggers(WorkerContext &context) NOVAINFRA_NOEXCEPT;
    void flushLogger(WorkerContext &context, const std::shared_ptr<AsyncLogger> &logger) NOVAINFRA_NOEXCEPT;
    void rememberLogger(const std::shared_ptr<AsyncLogger> &logger);
    void pruneExpiredLoggersLocked();
    void flushRegisteredLoggers() NOVAINFRA_NOEXCEPT;
    static void invokeCallback(const Callback &callback, const char *phase) NOVAINFRA_NOEXCEPT;
    static void reportWorkerFailure(const char *message) NOVAINFRA_NOEXCEPT;

    QueueType queue_;
    std::vector<std::thread> workerPool_;
    std::shared_ptr<std::atomic<bool>> workersStopped_{std::make_shared<std::atomic<bool>>(false)};

    static constexpr std::size_t kRegistryPruneInterval = 256;
    static constexpr std::size_t kThreadMaxNum = 1000;

    mutable std::mutex registryMutex_;
    std::unordered_map<AsyncLogger *, std::weak_ptr<AsyncLogger>> registeredLoggers_;
    std::size_t registrationsUntilPrune_{kRegistryPruneInterval};

    static thread_local WorkerContext *currentWorkerContext_;
};


/**
 * @brief Create the Registry's async worker. May be called once; call
 *        log::shutdown() before initialising again.
 * @throws std::logic_error if a worker is already configured. Replacing it
 *         would leave existing AsyncLoggers bound to the old, stopped worker.
 *         Use Registry::setWorker() for a deliberate replacement.
 */
inline void initAsyncLogThreadPool(std::size_t queueMaxItems, std::size_t threadMaxNum,
                                   AsyncLogThreadPool::Callback onStartFunc,
                                   AsyncLogThreadPool::Callback onStopFunc)
{
    if (Registry::instance().worker()) {
        NOVAINFRA_THROW(std::logic_error("async log thread pool is already initialized; "
                                         "call log::shutdown() before initializing it again"));
    }
    auto threadPool =
        std::make_shared<AsyncLogThreadPool>(queueMaxItems, threadMaxNum, onStartFunc, onStopFunc);
    if (!Registry::instance().setWorkerIfAbsent(threadPool)) {
        NOVAINFRA_THROW(std::logic_error("async log thread pool is already initialized; "
                                         "call log::shutdown() before initializing it again"));
    }
}

inline void initAsyncLogThreadPool(std::size_t queueMaxItems, std::size_t threadMaxNum,
                                   AsyncLogThreadPool::Callback onStartFunc)
{
    initAsyncLogThreadPool(queueMaxItems, threadMaxNum, onStartFunc, []() {});
}

inline void initAsyncLogThreadPool(std::size_t queueMaxItems, std::size_t threadMaxNum)
{
    initAsyncLogThreadPool(queueMaxItems, threadMaxNum, []() {}, []() {});
}

inline std::shared_ptr<AsyncLogThreadPool> asyncLogThreadPool()
{
    return Registry::instance().worker();
}

}  // namespace log::async
NOVAINFRA_NAMESPACE_END
