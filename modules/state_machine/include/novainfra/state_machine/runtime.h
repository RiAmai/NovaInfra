#pragma once

#include <novainfra/core/macros.h>
#include <novainfra/core/namespace.h>
#include <novainfra/state_machine/types.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>

NOVAINFRA_NAMESPACE_BEGIN
namespace statemachine {

/**
 * @brief 为 typed StateMachine 增加有界、串行的事件队列。
 *
 * Runtime 不拥有状态机对象，也不会创建线程。任意线程都可以调用 post()；
 * Runtime 通过注入的 executor 提交一个 drain 任务，并保证同一时刻只有一个
 * drain 任务调用状态机。没有 executor 时，poll() 会在调用线程中串行驱动状态机。
 *
 * executor 拒绝 drain 任务时，当前 post() 的事件不被接受（返回 EXECUTOR_REJECTED），
 * 之前已接受的事件留在队列中，由下一次 post()、waitIdle() 或 shutdown(DRAIN) 重新调度；
 * executor 拒绝不会使 Runtime 进入 FAILED。
 */
template <typename Machine>
class StateMachineRuntime
{
private:
    struct Shared;

    /** @brief 队列中保存的、已经拥有事件数据的任务。 */
    struct TaskBase {
        virtual ~TaskBase() = default;
        virtual void run(Shared &state) NOVAINFRA_NOEXCEPT = 0;
        /** @brief 入队序号，用于在 executor 拒绝时找回本次投递的事件。 */
        std::uint64_t sequence = 0;
    };
    using Task = std::unique_ptr<TaskBase>;

    template <typename Event>
    struct EventTaskImpl NOVAINFRA_FINAL : TaskBase {
        template <typename T>
        explicit EventTaskImpl(T &&value) : event(std::forward<T>(value))
        {
        }
        void run(Shared &state) NOVAINFRA_NOEXCEPT NOVAINFRA_OVERRIDE { state.process(event); }
        Event event;
    };

    struct Shared : std::enable_shared_from_this<Shared> {
        /** @brief 保存状态机引用和运行时配置；容量为零时修正为一。 */
        Shared(Machine &target, RuntimeOptions runtimeOptions)
            : machine(&target), options(std::move(runtimeOptions)), status(RuntimeStatus::RUNNING)
        {
            if (this->options.capacity == 0) {
                this->options.capacity = 1;
            }
        }

        /** @brief Runtime 不拥有的状态机指针；调用方必须保证其生命周期。 */
        Machine *machine;
        /** @brief 创建后不再修改的运行时配置。 */
        RuntimeOptions options;
        /** @brief 保护队列、状态和统计数据。 */
        mutable std::mutex mutex;
        /** @brief 串行化无 executor 模式下的 poll 调用。 */
        std::mutex pollMutex;
        /** @brief 等待队列排空和 drain 任务结束。 */
        std::condition_variable idle;
        /** @brief BLOCK 策略等待队列空间。 */
        std::condition_variable space;
        /** @brief 按投递顺序保存事件任务。 */
        std::deque<Task> queue;
        /** @brief 当前 Runtime 生命周期状态。 */
        RuntimeStatus status;
        /** @brief 是否仍接受新事件。 */
        bool accepting = true;
        /** @brief 是否已有 drain 任务（或 poll）负责排空队列。 */
        bool scheduled = false;
        /** @brief 当前负责排空队列的 drain 任务编号；编号不符的任务是过期任务，直接返回。 */
        std::uint64_t generation = 0;
        /** @brief 最近分配的 drain 任务编号。 */
        std::uint64_t nextGeneration = 0;
        /** @brief 最近分配的事件入队序号。 */
        std::uint64_t nextSequence = 0;
        /** @brief drain 任务把队列交接给新任务期间的状态，用于识别 executor 同步执行新任务。 */
        bool handoffActive = false;
        bool handoffRanInline = false;
        std::uint64_t handoffGeneration = 0;
        std::thread::id handoffThread;
        /** @brief 是否存在正在执行的 drain 任务。 */
        bool draining = false;
        /** @brief 当前 drain 任务所属线程，用于拒绝自等待操作。 */
        std::thread::id drainThread;
        /** @brief 累计处理统计；详细队列状态在 stats() 中补齐。 */
        RuntimeStats counters;

        /** @brief 调用错误回调，并隔离错误回调自身抛出的异常。 */
        static void reportError(const RuntimeOptions &options, std::type_index type,
                                std::exception_ptr exception) NOVAINFRA_NOEXCEPT
        {
            if (!options.onError) {
                return;
            }
            NOVAINFRA_TRY
            {
                options.onError(RuntimeError{type, exception});
            }
            NOVAINFRA_CATCH_ALL_BODY({})
        }

        /** @brief 调用事件处理观察回调，并隔离观察回调异常。 */
        static void reportProcessed(const RuntimeOptions &options, const ProcessReport &report) NOVAINFRA_NOEXCEPT
        {
            if (!options.onProcessed) {
                return;
            }
            NOVAINFRA_TRY
            {
                options.onProcessed(report);
            }
            NOVAINFRA_CATCH_ALL_BODY({})
        }

        /** @brief 调用未处理事件回调，并隔离观察回调异常。 */
        static void reportUnhandled(const RuntimeOptions &options, std::type_index type) NOVAINFRA_NOEXCEPT
        {
            if (!options.onUnhandledEvent) {
                return;
            }
            NOVAINFRA_TRY
            {
                options.onUnhandledEvent(type);
            }
            NOVAINFRA_CATCH_ALL_BODY({})
        }

        /**
         * @brief 将 Runtime 置为失败状态并清理尚未处理的事件。
         *
         * 状态机回调失败后不能继续假设状态图处于可恢复状态，因此停止接收事件。
         */
        void fail(std::type_index eventType, std::exception_ptr exception) NOVAINFRA_NOEXCEPT
        {
            std::deque<Task> retired;
            {
                std::lock_guard<std::mutex> lock(mutex);
                status = RuntimeStatus::FAILED;
                accepting = false;
                counters.status = status;
                counters.failed++;
                counters.dropped += queue.size();
                retired.swap(queue);
                scheduled = false;
                space.notify_all();
                idle.notify_all();
            }
            retired.clear();
            reportError(options, eventType, exception);
        }

        /**
         * @brief 把编号为 generation 的 drain 任务交给 executor。
         * @return executor 接受任务时返回 true；拒绝或抛出异常时返回 false，异常写入 error。
         */
        bool submitDrain(std::uint64_t drainGeneration, std::exception_ptr &error) NOVAINFRA_NOEXCEPT
        {
            NOVAINFRA_UNUSED(error);  // only assigned in the handler, which -fno-exceptions removes
            NOVAINFRA_TRY
            {
                auto self = this->shared_from_this();
                return options.executor([self, drainGeneration] { self->drainTask(drainGeneration); });
            }
            NOVAINFRA_CATCH_ALL_BODY({ error = std::current_exception(); })
            return false;
        }

        /**
         * @brief 为没有 drain 任务的非空队列（之前被 executor 拒绝）重新提交 drain 任务。
         *
         * 调用时持有 lock；调用 executor 期间会临时释放。
         * @return executor 接受时返回 true。
         */
        bool kick(std::unique_lock<std::mutex> &lock) NOVAINFRA_NOEXCEPT
        {
            scheduled = true;
            const auto drainGeneration = ++nextGeneration;
            generation = drainGeneration;
            lock.unlock();
            std::exception_ptr error;
            const bool accepted = submitDrain(drainGeneration, error);
            if (error) {
                reportError(options, typeid(void), error);
            }
            lock.lock();
            if (accepted) {
                return true;
            }
            ++counters.executorFailures;
            if (scheduled && generation == drainGeneration) {
                scheduled = false;
                if (!accepting) {
                    std::deque<Task> orphaned;
                    counters.dropped += queue.size();
                    orphaned.swap(queue);
                    if (!draining && status != RuntimeStatus::FAILED) {
                        status = RuntimeStatus::STOPPED;
                    }
                    counters.status = status;
                    counters.queued = queue.size();
                    space.notify_all();
                    idle.notify_all();
                    if (!orphaned.empty()) {
                        lock.unlock();
                        orphaned.clear();
                        lock.lock();
                    }
                    return false;
                }
                space.notify_all();
                idle.notify_all();
            }
            return false;
        }

        /** @brief 队列中有事件但没有 drain 任务负责（只在使用 executor 时可能出现）。 */
        bool stalled() const NOVAINFRA_NOEXCEPT
        {
            return options.executor && !scheduled && !queue.empty() && status != RuntimeStatus::FAILED;
        }

        /** @brief 将事件值移动保存到任务中，保证异步执行时事件仍然有效。 */
        template <typename Event>
        static Task makeTask(Event &&event)
        {
            using StoredEvent = std::decay_t<Event>;
            return std::make_unique<EventTaskImpl<StoredEvent>>(std::forward<Event>(event));
        }

        /** @brief 在 drain 线程中执行一个事件并更新处理统计。 */
        template <typename Event>
        void process(const Event &event) NOVAINFRA_NOEXCEPT
        {
            ProcessReport report;
            report.eventType = typeid(Event);
            NOVAINFRA_TRY
            {
                report.status =
                    machine->process_event(event) ? ProcessStatus::HANDLED : ProcessStatus::UNHANDLED;
                machine->flush_queue();
            }
            NOVAINFRA_CATCH_ALL_BODY({
                report.status = ProcessStatus::FAILED;
                report.exception = std::current_exception();
            })

            {
                std::lock_guard<std::mutex> lock(mutex);
                counters.processed++;
                if (report.status == ProcessStatus::HANDLED) {
                    counters.handled++;
                } else if (report.status == ProcessStatus::UNHANDLED) {
                    counters.unhandled++;
                }
            }
            reportProcessed(options, report);

            if (report.status == ProcessStatus::UNHANDLED) {
                reportUnhandled(options, report.eventType);
            } else if (report.status == ProcessStatus::FAILED) {
                fail(report.eventType, report.exception);
            }
        }

        /** @brief executor 中运行的 drain 任务入口。 */
        void drainTask(std::uint64_t drainGeneration) NOVAINFRA_NOEXCEPT
        {
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (handoffActive && handoffGeneration == drainGeneration &&
                    handoffThread == std::this_thread::get_id()) {
                    // The executor ran the handoff task inline; the handing-off
                    // drain continues instead of recursing once per batch.
                    handoffRanInline = true;
                    return;
                }
                if (!scheduled || generation != drainGeneration || draining) {
                    return;  // stale: rejected, superseded or discarded
                }
                beginDrainLocked();
            }
            const std::optional<std::size_t> limit =
                options.maxDrainBatch == 0 ? std::nullopt : std::optional<std::size_t>(options.maxDrainBatch);
            drainLoop(limit, drainGeneration);
        }

        void beginDrainLocked() NOVAINFRA_NOEXCEPT
        {
            draining = true;
            drainThread = std::this_thread::get_id();
            counters.status = status;
        }

        void finishDrainLocked() NOVAINFRA_NOEXCEPT
        {
            scheduled = false;
            draining = false;
            drainThread = std::thread::id{};
            if (!accepting && queue.empty() && status != RuntimeStatus::FAILED) {
                status = RuntimeStatus::STOPPED;
            }
            counters.status = status;
            counters.queued = queue.size();
            counters.active = 0;
            space.notify_all();
            idle.notify_all();
        }

        /**
         * @brief 按 FIFO 顺序排空事件队列。调用前必须已经 beginDrainLocked()。
         * @param limit 本次最多处理的事件数。
         * @param drainGeneration executor drain 任务编号；0 表示 poll()。达到 limit 时，
         *        executor 模式把剩余事件交给新的 drain 任务，poll() 直接返回。
         */
        void drainLoop(const std::optional<std::size_t> &limit, std::uint64_t drainGeneration) NOVAINFRA_NOEXCEPT
        {
            std::size_t drained = 0;
            for (;;) {
                Task task;
                std::uint64_t next = 0;
                {
                    std::unique_lock<std::mutex> lock(mutex);
                    if (queue.empty() || status == RuntimeStatus::FAILED ||
                        (drainGeneration == 0 && limit.has_value() && drained >= *limit)) {
                        finishDrainLocked();
                        return;
                    }
                    if (limit.has_value() && drained >= *limit) {
                        next = ++nextGeneration;
                        generation = next;
                        draining = false;
                        drainThread = std::thread::id{};
                        handoffActive = true;
                        handoffRanInline = false;
                        handoffGeneration = next;
                        handoffThread = std::this_thread::get_id();
                    } else {
                        task = std::move(queue.front());
                        queue.pop_front();
                        counters.queued = queue.size();
                        counters.active = 1;
                        space.notify_all();
                    }
                }

                if (next != 0) {
                    std::exception_ptr error;
                    const bool accepted = submitDrain(next, error);
                    if (error) {
                        reportError(options, typeid(void), error);
                    }
                    std::lock_guard<std::mutex> lock(mutex);
                    const bool ranInline = handoffActive && handoffGeneration == next && handoffRanInline;
                    if (handoffGeneration == next) {
                        handoffActive = false;
                        handoffThread = std::thread::id{};
                        idle.notify_all();
                    }
                    if (accepted && !ranInline) {
                        return;  // the new task owns the queue now
                    }
                    if (!scheduled || generation != next || draining) {
                        return;  // discarded meanwhile
                    }
                    if (!accepted) {
                        ++counters.executorFailures;
                        // Retire the rejected task's number in case the executor runs it anyway.
                        generation = ++nextGeneration;
                    }
                    // Rejected (or run inline): keep draining in this task.
                    beginDrainLocked();
                    drained = 0;
                    continue;
                }

                task->run(*this);
                // User payload destructors may call stats()/post(). They must
                // run without mutex and finish before this drain becomes idle.
                task.reset();
                ++drained;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    counters.active = 0;
                }
            }
        }

        /** @brief 等待 condition 满足 predicate，最多等待 timeout；kWaitForever 表示无限等待。 */
        template <typename Predicate>
        static bool waitWithTimeout(std::condition_variable &condition, std::unique_lock<std::mutex> &lock,
                                    std::chrono::milliseconds timeout, Predicate predicate)
        {
            constexpr auto kForeverThreshold = std::chrono::hours(24 * 365 * 100);
            if (timeout >= kForeverThreshold) {
                condition.wait(lock, predicate);
                return true;
            }
            return condition.wait_for(lock, timeout, predicate);
        }

        /** @brief 将已封装事件加入队列，并按需安排 drain 任务。 */
        PostStatus post(Task task)
        {
            std::uint64_t sequence = 0;
            std::uint64_t drainGeneration = 0;
            // Declared before the lock: user payloads must be destroyed unlocked.
            Task rejected;
            std::deque<Task> orphaned;
            std::exception_ptr error;
            {
                std::unique_lock<std::mutex> lock(mutex);
                const auto stopped = [this] {
                    return !accepting || status == RuntimeStatus::FAILED || status == RuntimeStatus::STOPPED;
                };
                if (stopped()) {
                    return PostStatus::STOPPED;
                }
                while (queue.size() >= options.capacity) {
                    if (options.queueFullPolicy == QueueFullPolicy::REJECT) {
                        return PostStatus::QUEUE_FULL;
                    }
                    if (options.queueFullPolicy == QueueFullPolicy::DROP_NEWEST) {
                        counters.dropped++;
                        return PostStatus::DROPPED;
                    }
                    if (draining && drainThread == std::this_thread::get_id()) {
                        return PostStatus::QUEUE_FULL;
                    }
                    const bool ready = waitWithTimeout(space, lock, options.blockTimeout, [this] {
                        return queue.size() < options.capacity || !accepting ||
                               status == RuntimeStatus::FAILED;
                    });
                    if (!accepting || status == RuntimeStatus::FAILED) {
                        return PostStatus::STOPPED;
                    }
                    if (!ready) {
                        return PostStatus::TIMEOUT;
                    }
                }
                sequence = ++nextSequence;
                task->sequence = sequence;
                queue.push_back(std::move(task));
                counters.queued = queue.size();
                if (!options.executor || scheduled) {
                    counters.accepted++;
                    return PostStatus::ACCEPTED;
                }
                scheduled = true;
                drainGeneration = ++nextGeneration;
                generation = drainGeneration;
            }

            const bool accepted = submitDrain(drainGeneration, error);
            if (error) {
                reportError(options, typeid(void), error);
            }
            std::lock_guard<std::mutex> lock(mutex);
            if (accepted) {
                counters.accepted++;
                return PostStatus::ACCEPTED;
            }
            // Rejected: withdraw this event, keep the ones other threads queued
            // meanwhile; the next post()/waitIdle()/shutdown() schedules them.
            ++counters.executorFailures;
            const auto found = std::find_if(queue.begin(), queue.end(),
                                            [sequence](const Task &item) { return item->sequence == sequence; });
            if (found != queue.end()) {
                rejected = std::move(*found);
                queue.erase(found);
            }
            if (scheduled && generation == drainGeneration) {
                scheduled = false;
                if (!accepting) {
                    // Shut down meanwhile: nobody will schedule the rest again.
                    counters.dropped += queue.size();
                    orphaned.swap(queue);
                    if (!draining && status != RuntimeStatus::FAILED) {
                        status = RuntimeStatus::STOPPED;
                    }
                    counters.status = status;
                }
            }
            counters.queued = queue.size();
            space.notify_all();
            idle.notify_all();
            return PostStatus::EXECUTOR_REJECTED;
        }

        /**
         * @brief 在无 executor 模式下由调用线程排空队列。
         * @param limit 本次最多处理的事件数。
         * @return 本次实际处理的事件数量。
         */
        std::size_t poll(const std::optional<std::size_t> &limit)
        {
            if (options.executor) {
                NOVAINFRA_THROW(std::logic_error("StateMachineRuntime::poll requires no executor"));
                return 0;
            }
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (draining && drainThread == std::this_thread::get_id()) {
                    NOVAINFRA_THROW(
                        std::logic_error("StateMachineRuntime::poll cannot be called from a task"));
                    return 0;
                }
            }
            std::unique_lock<std::mutex> pollLock(pollMutex);
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (draining && drainThread == std::this_thread::get_id()) {
                    NOVAINFRA_THROW(
                        std::logic_error("StateMachineRuntime::poll cannot be called from a task"));
                    return 0;
                }
                if (!scheduled && !queue.empty()) {
                    scheduled = true;
                }
            }
            std::size_t processedBefore;
            {
                std::lock_guard<std::mutex> lock(mutex);
                processedBefore = static_cast<std::size_t>(counters.processed);
                beginDrainLocked();
            }
            drainLoop(limit, 0);
            std::lock_guard<std::mutex> lock(mutex);
            return static_cast<std::size_t>(counters.processed - processedBefore);
        }

        /** @brief 停止接收事件，并按指定策略排空或丢弃队列。 */
        void shutdown(ShutdownMode mode) NOVAINFRA_NOEXCEPT
        {
            std::deque<Task> retired;
            std::unique_lock<std::mutex> lock(mutex);
            accepting = false;
            if (mode == ShutdownMode::DISCARD) {
                counters.dropped += queue.size();
                retired.swap(queue);
                if (!draining) {
                    scheduled = false;
                }
            } else if (stalled() && !kick(lock)) {
                // Events stranded by an earlier rejection, and the executor still
                // rejects: nothing will ever run them, so DRAIN drops them.
                counters.dropped += queue.size();
                retired.swap(queue);
            }
            if (status != RuntimeStatus::FAILED) {
                status = (queue.empty() && !draining) ? RuntimeStatus::STOPPED : RuntimeStatus::STOPPING;
            }
            counters.status = status;
            counters.queued = queue.size();
            space.notify_all();
            idle.notify_all();
        }

        void dispose() NOVAINFRA_NOEXCEPT
        {
            shutdown(ShutdownMode::DISCARD);
            {
                std::lock_guard<std::mutex> lock(mutex);
                const auto selfThread = std::this_thread::get_id();
                if ((draining && drainThread == selfThread) ||
                    (handoffActive && handoffThread == selfThread)) {
                    std::terminate();
                }
            }
            std::unique_lock<std::mutex> pollLock(pollMutex);
            std::unique_lock<std::mutex> lock(mutex);
            // A delayed executor closure owns Shared and will find an empty
            // queue. Wait until any active drain or batch handoff finishes.
            idle.wait(lock, [this] { return !draining && !handoffActive; });
        }

        /** @brief 等待队列为空且当前 drain 任务结束。 */
        bool waitIdle()
        {
            std::unique_lock<std::mutex> lock(mutex);
            const auto selfThread = std::this_thread::get_id();
            if ((draining && drainThread == selfThread) || (handoffActive && handoffThread == selfThread)) {
                NOVAINFRA_THROW(std::logic_error("StateMachineRuntime::waitIdle cannot run from a task"));
                return false;
            }
            for (;;) {
                if (queue.empty() && !draining && !handoffActive && !scheduled && counters.active == 0) {
                    return true;
                }
                if (stalled()) {
                    if (!kick(lock)) {
                        return false;
                    }
                    continue;
                }
                idle.wait(lock);
            }
        }

        /** @brief 在锁内复制一份当前运行统计快照。 */
        RuntimeStats stats() const
        {
            std::lock_guard<std::mutex> lock(mutex);
            RuntimeStats result = counters;
            result.status = status;
            result.queued = queue.size();
            result.active = counters.active;
            return result;
        }
    };

public:
    /**
     * @brief 创建状态机 Runtime。
     * @param machine 要驱动的状态机；Runtime 不拥有该对象。
     * @param options 队列、executor 和观察回调配置。
     */
    explicit StateMachineRuntime(Machine &machine, RuntimeOptions options = {})
        : state_(std::make_shared<Shared>(machine, std::move(options)))
    {
    }

    /** @brief 丢弃待处理事件并等待正在执行的事件；禁止在自身回调中析构。 */
    ~StateMachineRuntime() NOVAINFRA_NOEXCEPT { state_->dispose(); }

    NOVAINFRA_DISABLE_COPY_MOVE(StateMachineRuntime)

    /**
     * @brief 从任意线程投递一个事件。
     * @param event 要复制或移动到队列中的 typed event。
     * @return 投递结果；成功时返回 ACCEPTED。
     */
    template <typename Event>
    PostStatus post(Event &&event)
    {
        return state_->post(Shared::makeTask(std::forward<Event>(event)));
    }

    /** @brief 无 executor 时在当前线程处理事件，直到队列暂时为空。 */
    std::size_t poll() { return state_->poll(std::nullopt); }
    /** @brief 无 executor 时在当前线程最多处理 maxEvents 个事件。 */
    std::size_t poll(std::size_t maxEvents) { return state_->poll(maxEvents); }
    /**
     * @brief 停止接收事件；DRAIN 会处理已接受事件，DISCARD 会丢弃队列。
     * @note DRAIN 时如果队列中的事件因 executor 拒绝而没有 drain 任务，会重新提交一次；
     *       再次被拒绝则丢弃这些事件（计入 dropped）。
     */
    void shutdown(ShutdownMode mode = ShutdownMode::DRAIN) NOVAINFRA_NOEXCEPT { state_->shutdown(mode); }
    /**
     * @brief 等待当前队列排空；不能从 Runtime 的 drain 回调中调用。
     *
     * 队列中留有之前被 executor 拒绝调度的事件时，会重新提交 drain 任务。
     * @return 队列已排空返回 true；executor 再次拒绝、队列仍有事件时返回 false。
     */
    bool waitIdle() { return state_->waitIdle(); }
    /** @brief 返回当前运行状态和累计计数的快照。 */
    RuntimeStats stats() const { return state_->stats(); }
    /** @brief 返回 Runtime 是否仍接受新事件。 */
    bool accepting() const { return stats().status == RuntimeStatus::RUNNING; }

private:
    std::shared_ptr<Shared> state_;
};

}  // 状态机命名空间
NOVAINFRA_NAMESPACE_END
