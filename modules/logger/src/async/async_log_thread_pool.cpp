#include <novainfra/logger/async/async_log_thread_pool.h>
#include <novainfra/logger/async/async_logger.h>

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <exception>
#include <stdexcept>
#include <string>
#include <utility>

NOVAINFRA_NAMESPACE_BEGIN
namespace log::async {

thread_local AsyncLogThreadPool::WorkerContext *AsyncLogThreadPool::currentWorkerContext_ = nullptr;

AsyncLogThreadPool::AsyncLogThreadPool(std::size_t queueMaxItems, std::size_t threadMaxNum,
                                       Callback onStartFunc, Callback onStopFunc)
    : queue_(queueMaxItems)
{
    if (threadMaxNum == 0 || threadMaxNum > kThreadMaxNum) {
        NOVAINFRA_THROW(std::invalid_argument("AsyncLogThreadPool thread count must be between 1 and 1000"));
    }

    workerPool_.reserve(threadMaxNum);
    NOVAINFRA_TRY
    {
        for (std::size_t index = 0; index < threadMaxNum; ++index) {
            workerPool_.emplace_back([this, onStartFunc, onStopFunc] {
                invokeCallback(onStartFunc, "start");
                workerLoop();
                invokeCallback(onStopFunc, "stop");
            });
        }
    }
    NOVAINFRA_CATCH_ALL_BODY({
        for (std::size_t index = workerPool_.size(); index > 0; --index) {
            queue_.enqueue(detail::AsyncLogMsg(detail::AsyncMsgType::TERMINATE));
        }
        for (auto &worker : workerPool_) {
            if (worker.joinable()) {
                worker.join();
            }
        }
        workersStopped_->store(true, std::memory_order_release);
        NOVAINFRA_RETHROW_CURRENT();
    })
}

AsyncLogThreadPool::AsyncLogThreadPool(std::size_t queueMaxItems, std::size_t threadMaxNum,
                                       Callback onStartFunc)
    : AsyncLogThreadPool(queueMaxItems, threadMaxNum, std::move(onStartFunc), Callback{})
{
}

AsyncLogThreadPool::AsyncLogThreadPool(std::size_t queueMaxItems, std::size_t threadMaxNum)
    : AsyncLogThreadPool(queueMaxItems, threadMaxNum, Callback{}, Callback{})
{
}

AsyncLogThreadPool::~AsyncLogThreadPool() NOVAINFRA_NOEXCEPT
{
    if (currentWorkerContext_ != nullptr && currentWorkerContext_->pool == this) {
        std::fputs("[*** ASYNC LOG ERROR ***] AsyncLogThreadPool cannot be destroyed by its worker thread\n",
                   stderr);
        std::terminate();
    }

    for (std::size_t index = 0; index < workerPool_.size(); ++index) {
        queue_.enqueue(detail::AsyncLogMsg(detail::AsyncMsgType::TERMINATE));
    }
    for (auto &worker : workerPool_) {
        if (worker.joinable()) {
            worker.join();
        }
    }
    flushRegisteredLoggers();
    workersStopped_->store(true, std::memory_order_release);
}

std::size_t AsyncLogThreadPool::overrunCounter()
{
    return queue_.overrunCounter();
}

void AsyncLogThreadPool::resetOverrunCounter()
{
    queue_.resetOverrunCounter();
}

std::size_t AsyncLogThreadPool::discardCounter() const
{
    return queue_.discardCounter();
}

void AsyncLogThreadPool::resetDiscardCounter()
{
    queue_.resetDiscardCounter();
}

std::size_t AsyncLogThreadPool::queueSize()
{
    return queue_.size();
}

void AsyncLogThreadPool::postLog(std::shared_ptr<AsyncLogger> &&logger, const detail::LogMsg &msg,
                                 AsyncOverflowPolicy policy)
{
    detail::LogMsg ownedNameMsg = msg;
    if (logger && msg.loggerName == logger->name()) {
        // Rebind to logger->name() (kept alive by loggerPtr) so backtrace replays
        // whose LogMsgBuffer::loggerName points into a transient buffer do not dangle.
        ownedNameMsg.loggerName = logger->name();
    }
    postAsyncMsg(detail::AsyncLogMsg(std::move(logger), detail::AsyncMsgType::LOG, ownedNameMsg), policy);
}

void AsyncLogThreadPool::postFlush(std::shared_ptr<AsyncLogger> &&logger)
{
    auto *context = currentWorkerContext_;
    if (context != nullptr && context->pool == this) {
        if (context->isFlushing || !logger) {
            return;
        }
        const auto alreadyPending =
            std::find(context->pendingFlushLoggers.begin(), context->pendingFlushLoggers.end(), logger) !=
            context->pendingFlushLoggers.end();
        if (!alreadyPending) {
            context->pendingFlushLoggers.push_back(std::move(logger));
        }
        return;
    }

    // Flush controls always use BLOCK. They must not be dropped by an overflow
    // policy selected for ordinary log messages.
    postAsyncMsg(detail::AsyncLogMsg(std::move(logger), detail::AsyncMsgType::FLUSH),
                 AsyncOverflowPolicy::BLOCK);
}

bool AsyncLogThreadPool::onWorkerThread() const NOVAINFRA_NOEXCEPT
{
    return currentWorkerContext_ != nullptr && currentWorkerContext_->pool == this;
}

void AsyncLogThreadPool::postControl(std::shared_ptr<AsyncLogger> &&logger, detail::AsyncControl &&work)
{
    auto *context = currentWorkerContext_;
    if (context != nullptr && context->pool == this) {
        // Queueing (and possibly waiting for room) from a worker could
        // deadlock; run it right after the message being processed.
        context->pendingControls.emplace_back(std::move(logger), std::move(work));
        return;
    }
    // Control messages always use BLOCK: dropping one would silently lose configuration.
    queue_.enqueue(detail::AsyncLogMsg(std::move(logger), std::move(work)));
}

void AsyncLogThreadPool::runControl(AsyncLogger &logger, const detail::AsyncControl &work) NOVAINFRA_NOEXCEPT
{
    NOVAINFRA_TRY
    {
        work(logger);
    }
    NOVAINFRA_CATCH_STD_BODY({ logger.errHandler(std::string("async sink update failed: ") + ex.what()); })
    NOVAINFRA_CATCH_ALL_BODY({ logger.errHandler("async sink update failed with an unknown exception"); })
}

void AsyncLogThreadPool::postAsyncMsg(detail::AsyncLogMsg &&newMsg, AsyncOverflowPolicy policy)
{
    if (onWorkerThread()) {
        // A worker logging into its own full queue would wait for itself.
        // Drop the message instead and count it.
        if (policy == AsyncOverflowPolicy::OVER_RUN_OLDEST &&
            queue_.enqueueNoWait(std::move(newMsg), [](const detail::AsyncLogMsg &oldest) {
                return oldest.msgType == detail::AsyncMsgType::LOG;
            })) {
            return;
        }
        queue_.enqueueIfHaveRoom(std::move(newMsg));
        return;
    }
    switch (policy) {
        case AsyncOverflowPolicy::BLOCK:
            queue_.enqueue(std::move(newMsg));
            return;
        case AsyncOverflowPolicy::OVER_RUN_OLDEST:
            if (!queue_.enqueueNoWait(std::move(newMsg), [](const detail::AsyncLogMsg &oldest) {
                    return oldest.msgType == detail::AsyncMsgType::LOG;
                })) {
                // A control message is at the head. Preserve it and wait for
                // room rather than violating reliable flush/shutdown ordering.
                queue_.enqueue(std::move(newMsg));
            }
            return;
        case AsyncOverflowPolicy::DISCARD_NEW:
            queue_.enqueueIfHaveRoom(std::move(newMsg));
            return;
    }
    NOVAINFRA_THROW(std::invalid_argument("Invalid async overflow policy"));
}

void AsyncLogThreadPool::workerLoop() NOVAINFRA_NOEXCEPT
{
    WorkerContext context;
    context.pool = this;
    currentWorkerContext_ = &context;

    while (true) {
        bool keepRunning = true;
        NOVAINFRA_TRY
        {
            keepRunning = processNextMsg(context);
        }
        NOVAINFRA_CATCH_STD_BODY({ reportWorkerFailure(ex.what()); })
        NOVAINFRA_CATCH_ALL_BODY({ reportWorkerFailure("unknown exception escaped async logger backend"); })
        flushPendingLoggers(context);
        if (!keepRunning) {
            break;
        }
    }

    currentWorkerContext_ = nullptr;
}

bool AsyncLogThreadPool::processNextMsg(WorkerContext &context)
{
    detail::AsyncLogMsg incomingAsyncMsg;
    queue_.dequeue(incomingAsyncMsg);

    switch (incomingAsyncMsg.msgType) {
        case detail::AsyncMsgType::LOG: {
            if (!incomingAsyncMsg.loggerPtr) {
                reportWorkerFailure("async log message has no logger");
                return true;
            }
            rememberLogger(incomingAsyncMsg.loggerPtr);
            incomingAsyncMsg.loggerPtr->backendSinkIt(incomingAsyncMsg);
            if (incomingAsyncMsg.loggerPtr->shouldFlush(incomingAsyncMsg.level)) {
                flushLogger(context, incomingAsyncMsg.loggerPtr);
            }
            return true;
        }

        case detail::AsyncMsgType::FLUSH: {
            if (!incomingAsyncMsg.loggerPtr) {
                reportWorkerFailure("async flush message has no logger");
                return true;
            }
            rememberLogger(incomingAsyncMsg.loggerPtr);
            flushLogger(context, incomingAsyncMsg.loggerPtr);
            return true;
        }

        case detail::AsyncMsgType::CONTROL: {
            if (!incomingAsyncMsg.loggerPtr || !incomingAsyncMsg.control()) {
                reportWorkerFailure("async control message has no logger");
                return true;
            }
            runControl(*incomingAsyncMsg.loggerPtr, *incomingAsyncMsg.control());
            return true;
        }

        case detail::AsyncMsgType::TERMINATE:
            return false;

        default:
            assert(false);
            return true;
    }
}

void AsyncLogThreadPool::flushPendingLoggers(WorkerContext &context) NOVAINFRA_NOEXCEPT
{
    // Controls run before flushes: a flush requested after a formatter change
    // should observe it. A control may queue further controls; run them too.
    while (!context.pendingControls.empty()) {
        auto controls = std::move(context.pendingControls);
        context.pendingControls.clear();
        for (const auto &entry : controls) {
            runControl(*entry.first, entry.second);
        }
    }
    if (context.pendingFlushLoggers.empty() || context.isFlushing) {
        return;
    }

    auto pending = std::move(context.pendingFlushLoggers);
    context.pendingFlushLoggers.clear();
    for (const auto &logger : pending) {
        flushLogger(context, logger);
    }
}

void AsyncLogThreadPool::flushLogger(WorkerContext &context,
                                     const std::shared_ptr<AsyncLogger> &logger) NOVAINFRA_NOEXCEPT
{
    if (!logger || context.isFlushing) {
        return;
    }

    context.isFlushing = true;
    NOVAINFRA_TRY
    {
        logger->backendFlush();
    }
    NOVAINFRA_CATCH_STD_BODY({ reportWorkerFailure(ex.what()); })
    NOVAINFRA_CATCH_ALL_BODY({ reportWorkerFailure("unknown exception while flushing async logger"); })
    context.isFlushing = false;
}

void AsyncLogThreadPool::rememberLogger(const std::shared_ptr<AsyncLogger> &logger)
{
    if (logger->workerRegistered_.exchange(true, std::memory_order_acq_rel)) {
        return;
    }

    NOVAINFRA_TRY
    {
        std::lock_guard<std::mutex> lock(registryMutex_);
        registeredLoggers_.insert_or_assign(logger.get(), logger);
        if (--registrationsUntilPrune_ == 0) {
            pruneExpiredLoggersLocked();
            registrationsUntilPrune_ = kRegistryPruneInterval;
        }
    }
    NOVAINFRA_CATCH_ALL_BODY({
        logger->workerRegistered_.store(false, std::memory_order_release);
        NOVAINFRA_RETHROW_CURRENT();
    })
}

void AsyncLogThreadPool::pruneExpiredLoggersLocked()
{
    for (auto it = registeredLoggers_.begin(); it != registeredLoggers_.end();) {
        if (it->second.expired()) {
            it = registeredLoggers_.erase(it);
        } else {
            ++it;
        }
    }
}

void AsyncLogThreadPool::flushRegisteredLoggers() NOVAINFRA_NOEXCEPT
{
    std::vector<std::shared_ptr<AsyncLogger>> liveLoggers;
    {
        std::lock_guard<std::mutex> lock(registryMutex_);
        liveLoggers.reserve(registeredLoggers_.size());
        for (auto &entry : registeredLoggers_) {
            if (auto logger = entry.second.lock()) {
                liveLoggers.push_back(std::move(logger));
            }
        }
        registeredLoggers_.clear();
    }

    WorkerContext context;
    context.pool = this;
    for (const auto &logger : liveLoggers) {
        flushLogger(context, logger);
    }
}

void AsyncLogThreadPool::invokeCallback(const Callback &callback, const char *phase) NOVAINFRA_NOEXCEPT
{
    if (!callback) {
        return;
    }
    NOVAINFRA_UNUSED(phase);  // only referenced by the handler, which -fno-exceptions removes
    NOVAINFRA_TRY
    {
        callback();
    }
    NOVAINFRA_CATCH_STD_BODY({
        char message[256];
        std::snprintf(message, sizeof(message), "async worker %s callback failed: %s", phase, ex.what());
        reportWorkerFailure(message);
    })
    NOVAINFRA_CATCH_ALL_BODY(
        { reportWorkerFailure("async worker callback failed with an unknown exception"); })
}

void AsyncLogThreadPool::reportWorkerFailure(const char *message) NOVAINFRA_NOEXCEPT
{
    std::fprintf(stderr, "[*** ASYNC LOG ERROR ***] %s\n", message);
}

}  // namespace log::async
NOVAINFRA_NAMESPACE_END
