#include <novainfra/event_bus/event_bus.h>

#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <vector>

NOVAINFRA_NAMESPACE_BEGIN
namespace eventbus {
namespace detail {

namespace {
// Per-thread stack of active dispatches. A scope with a slot marks a running
// subscription callback; a scope without one marks an asynchronous drain.
struct DispatchScope {
    DispatchScope(const void *scopeOwner, const Slot *scopeSlot) NOVAINFRA_NOEXCEPT : owner(scopeOwner),
                                                                                      slot(scopeSlot),
                                                                                      previous(current)
    {
        current = this;
    }
    ~DispatchScope() { current = previous; }
    DispatchScope(const DispatchScope &) = delete;
    DispatchScope &operator=(const DispatchScope &) = delete;

    static bool contains(const void *owner) NOVAINFRA_NOEXCEPT
    {
        for (auto scope = current; scope; scope = scope->previous) {
            if (scope->owner == owner) {
                return true;
            }
        }
        return false;
    }

    // Number of callbacks of `target` running on this thread.
    static std::uint32_t count(const Slot *target) NOVAINFRA_NOEXCEPT
    {
        std::uint32_t result = 0;
        for (auto scope = current; scope; scope = scope->previous) {
            if (scope->slot == target) {
                ++result;
            }
        }
        return result;
    }

    const void *owner;
    const Slot *slot;
    const DispatchScope *previous;
    static thread_local const DispatchScope *current;
};

thread_local const DispatchScope *DispatchScope::current = nullptr;

// A drain task handing its channel to a new task. If the executor runs the new
// task inline, the task records that and returns, and the handing-off drain
// keeps going; otherwise inline executors would recurse once per batch.
struct InlineHandoff {
    const void *channel;
    std::uint64_t generation;
    bool ranInline;
    static thread_local InlineHandoff *current;
};

thread_local InlineHandoff *InlineHandoff::current = nullptr;

// Mark a callback as running before checking `active`, so cancelSlot() either
// sees it in flight or this thread sees the slot inactive (seq_cst Dekker pair).
bool enterSlot(Slot &slot) NOVAINFRA_NOEXCEPT
{
    slot.inFlight.fetch_add(1);
    return slot.active.load();
}

void leaveSlot(Slot &slot) NOVAINFRA_NOEXCEPT
{
    slot.inFlight.fetch_sub(1);
    if (slot.waiters.load() != 0) {
        std::lock_guard<std::mutex> lock(slot.mutex);
        slot.drained.notify_all();
    }
}

template <typename Predicate>
bool waitWithTimeout(std::condition_variable &condition, std::unique_lock<std::mutex> &lock,
                     std::chrono::milliseconds timeout, Predicate predicate)
{
    // Durations this long are "forever" and would overflow steady_clock::now() + timeout.
    constexpr auto kForeverThreshold = std::chrono::hours(24 * 365 * 100);
    if (timeout >= kForeverThreshold) {
        condition.wait(lock, predicate);
        return true;
    }
    return condition.wait_for(lock, timeout, predicate);
}
}  // namespace

void cancelSlot(Slot &slot) NOVAINFRA_NOEXCEPT
{
    slot.active.store(false);
    // Callbacks of this slot further up this thread's stack cannot finish
    // while we wait; only wait for the ones running on other threads.
    const auto own = DispatchScope::count(&slot);
    if (slot.inFlight.load() <= own) {
        return;
    }
    slot.waiters.fetch_add(1);
    {
        std::unique_lock<std::mutex> lock(slot.mutex);
        slot.drained.wait(lock, [&slot, own] { return slot.inFlight.load() <= own; });
    }
    slot.waiters.fetch_sub(1);
}

struct State::Impl : std::enable_shared_from_this<State::Impl> {
    struct Envelope {
        std::shared_ptr<const void> payload;
        std::vector<std::shared_ptr<Slot>> slots;
        std::uint64_t sequence = 0;
    };
    struct Channel {
        std::vector<std::shared_ptr<Slot>> slots;
        std::deque<Envelope> queue;
        // True while exactly one drain task owns this channel. The owner is
        // identified by `generation`; tasks with an older generation are stale.
        bool scheduled = false;
        std::uint64_t generation = 0;
    };

    // Retire inactive callbacks outside mutex: captures may reenter the bus.
    static void prune(std::vector<std::shared_ptr<Slot>> &slots, std::vector<std::shared_ptr<Slot>> &retired)
    {
        auto output = slots.begin();
        for (auto current = slots.begin(); current != slots.end(); ++current) {
            if (!(*current)->active.load(std::memory_order_acquire)) {
                retired.push_back(std::move(*current));
            } else {
                if (output != current) {
                    *output = std::move(*current);
                }
                ++output;
            }
        }
        slots.erase(output, slots.end());
    }

    explicit Impl(EventBusOptions value) : options(std::move(value))
    {
        if (options.queueCapacity == 0) {
            NOVAINFRA_THROW(std::invalid_argument("EventBus queue capacity must be greater than zero"));
        }
    }

    // Run one subscription callback, isolating its exception.
    void invoke(std::type_index type, Slot &slot, const void *event, DispatchReport &report) NOVAINFRA_NOEXCEPT
    {
        NOVAINFRA_UNUSED(type);  // only used by the handler, which -fno-exceptions removes
        if (!enterSlot(slot)) {
            leaveSlot(slot);
            return;
        }
        {
            DispatchScope scope(this, &slot);
            NOVAINFRA_TRY
            {
                slot.callback(event);
                ++report.delivered;
            }
            NOVAINFRA_CATCH_ALL_BODY({
                ++report.failed;
                CallbackError error{type, slot.id, std::current_exception()};
                const auto handler = options.onError;
                if (handler) {
                    NOVAINFRA_TRY
                    {
                        handler(error);
                    }
                    NOVAINFRA_CATCH_ALL_BODY({})
                } else {
                    std::fprintf(stderr, "[EventBus] callback %llu failed\n",
                                 static_cast<unsigned long long>(slot.id));
                }
            })
        }
        leaveSlot(slot);
    }

    // Hand a drain task for `type` to the executor. Returns false if it was
    // rejected or the executor threw; the task must then never run.
    bool submit(std::type_index type, std::uint64_t generation) NOVAINFRA_NOEXCEPT
    {
        NOVAINFRA_TRY
        {
            return options.executor([weakImpl = weak_from_this(), type, generation] {
                if (auto state = weakImpl.lock()) {
                    state->drain(type, generation);
                }
            });
        }
        NOVAINFRA_CATCH_ALL_BODY({})
        return false;
    }

    // Schedule channels whose events were left without a drain task by an
    // executor rejection. Called with `lock` held; unlocks it while calling
    // the executor. If `retired` is set, a channel whose task is rejected again
    // has its events dropped into it (shutdown must not wait for them forever).
    void rescheduleStalled(std::unique_lock<std::mutex> &lock,
                           std::vector<std::deque<Envelope>> *retired) NOVAINFRA_NOEXCEPT
    {
        maybeStalled = false;
        std::vector<std::pair<std::type_index, std::uint64_t>> pending;
        for (auto &entry : channels) {
            auto &channel = *entry.second;
            if (!channel.scheduled && !channel.queue.empty()) {
                channel.scheduled = true;
                channel.generation = ++nextGeneration;
                pending.emplace_back(entry.first, channel.generation);
            }
        }
        std::vector<std::deque<Envelope>> localRetired;
        for (const auto &item : pending) {
            lock.unlock();
            const bool accepted = submit(item.first, item.second);
            lock.lock();
            if (accepted) {
                continue;
            }
            ++stats.executorFailures;
            auto &channel = *channels[item.first];
            if (!channel.scheduled || channel.generation != item.second) {
                continue;
            }
            channel.scheduled = false;
            if (retired || !accepting) {
                stats.dropped += channel.queue.size();
                stats.queued -= channel.queue.size();
                auto &bucket = retired ? *retired : localRetired;
                bucket.emplace_back();
                bucket.back().swap(channel.queue);
            } else if (!channel.queue.empty()) {
                maybeStalled = true;
            }
        }
        if (!pending.empty()) {
            capacity.notify_all();
            idle.notify_all();
        }
        if (!localRetired.empty()) {
            lock.unlock();
            localRetired.clear();
            lock.lock();
        }
    }

    // Deliver queued events of one type in FIFO order. At most
    // options.maxDrainBatch events are delivered before the channel is handed
    // to a fresh executor task, so one busy type cannot monopolise a worker.
    void drain(std::type_index type, std::uint64_t generation) NOVAINFRA_NOEXCEPT
    {
        std::shared_ptr<Channel> channel;
        {
            std::lock_guard<std::mutex> lock(mutex);
            auto found = channels.find(type);
            if (found == channels.end()) {
                return;
            }
            channel = found->second;
            if (!channel->scheduled || channel->generation != generation) {
                return;  // stale task: its scheduling was rejected or superseded
            }
        }
        if (auto handoff = InlineHandoff::current) {
            if (handoff->channel == channel.get() && handoff->generation == generation) {
                handoff->ranInline = true;
                return;
            }
        }

        DispatchScope drainScope(this, nullptr);
        std::size_t batch = 0;
        Envelope item;
        for (;;) {
            std::uint64_t next = 0;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (channel->queue.empty()) {
                    channel->scheduled = false;
                    capacity.notify_all();
                    idle.notify_all();
                    return;
                }
                if (options.maxDrainBatch != 0 && batch >= options.maxDrainBatch) {
                    next = ++nextGeneration;
                    channel->generation = next;
                } else {
                    item = std::move(channel->queue.front());
                    channel->queue.pop_front();
                    --stats.queued;
                    ++stats.active;
                }
            }

            if (next != 0) {
                InlineHandoff handoff{channel.get(), next, false};
                const auto previousHandoff = InlineHandoff::current;
                InlineHandoff::current = &handoff;
                const bool accepted = submit(type, next);
                InlineHandoff::current = previousHandoff;
                if (accepted && !handoff.ranInline) {
                    return;  // the new task owns the channel now
                }
                std::lock_guard<std::mutex> lock(mutex);
                if (!channel->scheduled || channel->generation != next) {
                    return;
                }
                if (!accepted) {
                    ++stats.executorFailures;
                    // Retire the rejected task's generation in case the executor runs it anyway.
                    channel->generation = ++nextGeneration;
                }
                // Rejected (or run inline): keep draining in this task.
                batch = 0;
                continue;
            }

            capacity.notify_all();
            DispatchReport report;
            for (const auto &slot : item.slots) {
                invoke(type, *slot, item.payload.get(), report);
            }
            // Release user resources before reporting idle.
            item = {};
            ++batch;
            {
                std::lock_guard<std::mutex> lock(mutex);
                stats.delivered += report.delivered;
                stats.failed += report.failed;
                --stats.active;
                if (stats.queued == 0 && stats.active == 0) {
                    idle.notify_all();
                }
            }
        }
    }

    EventBusOptions options;
    mutable std::mutex mutex;
    std::condition_variable capacity;
    std::condition_variable idle;
    std::unordered_map<std::type_index, std::shared_ptr<Channel>> channels;
    std::uint64_t nextId = 1;
    std::uint64_t nextGeneration = 0;
    std::uint64_t nextSequence = 0;
    // Set when an executor rejection may have left queued events without a
    // drain task; the next publish of any type schedules them again.
    bool maybeStalled = false;
    EventBusStats stats;
    bool accepting = true;
};

State::State(EventBusOptions options) : impl_(std::make_shared<Impl>(std::move(options))) {}

std::shared_ptr<Slot> State::subscribe(std::type_index type, std::function<void(const void *)> callback)
{
    std::vector<std::shared_ptr<Slot>> retired;
    auto slot = std::make_shared<Slot>(0, std::move(callback));
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (!impl_->accepting) {
        NOVAINFRA_THROW(std::runtime_error("EventBus is shut down"));
    }
    auto &channel = impl_->channels[type];
    if (!channel) {
        channel = std::make_shared<Impl::Channel>();
    }
    auto &slots = channel->slots;
    Impl::prune(slots, retired);
    slot->id = impl_->nextId++;
    channel->slots.push_back(slot);
    return slot;
}

DispatchReport State::publish(std::type_index type, const void *event)
{
    std::vector<std::shared_ptr<Slot>> slots;
    std::vector<std::shared_ptr<Slot>> retired;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (!impl_->accepting) {
            NOVAINFRA_THROW(std::runtime_error("EventBus is shut down"));
        }
        auto found = impl_->channels.find(type);
        if (found == impl_->channels.end()) {
            return {};
        }
        auto &registered = found->second->slots;
        Impl::prune(registered, retired);
        slots = registered;
    }

    DispatchReport report;
    for (const auto &slot : slots) {
        impl_->invoke(type, *slot, event, report);
    }

    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->stats.delivered += report.delivered;
    impl_->stats.failed += report.failed;
    return report;
}

AsyncPublishStatus State::enqueue(std::type_index type, std::shared_ptr<const void> event, bool mayBlock)
{
    auto &impl = *impl_;
    std::shared_ptr<Impl::Channel> channel;
    std::uint64_t generation = 0;
    std::uint64_t sequence = 0;
    // Declared before the locks so user payloads and captures die unlocked.
    std::vector<std::shared_ptr<Slot>> retired;
    std::vector<std::shared_ptr<Slot>> slots;
    Impl::Envelope rejected;
    std::deque<Impl::Envelope> orphaned;
    {
        std::unique_lock<std::mutex> lock(impl.mutex);
        if (!impl.accepting) {
            return AsyncPublishStatus::STOPPED;
        }
        if (!impl.options.executor) {
            return AsyncPublishStatus::NO_EXECUTOR;
        }
        auto &entry = impl.channels[type];
        if (!entry) {
            entry = std::make_shared<Impl::Channel>();
        }
        channel = entry;
        Impl::prune(channel->slots, retired);
        for (const auto &slot : channel->slots) {
            if (slot->active.load(std::memory_order_acquire)) {
                slots.push_back(slot);
            }
        }
        if (slots.empty()) {
            return AsyncPublishStatus::NO_SUBSCRIBERS;
        }

        if (impl.maybeStalled) {
            // Retry events stranded by an earlier executor rejection.
            impl.rescheduleStalled(lock, nullptr);
            if (!impl.accepting) {
                return AsyncPublishStatus::STOPPED;
            }
        }
        if (impl.stats.queued >= impl.options.queueCapacity) {
            if (mayBlock && impl.options.queueFullPolicy == QueueFullPolicy::BLOCK) {
                if (DispatchScope::contains(&impl)) {
                    NOVAINFRA_THROW(std::logic_error("EventBus callback cannot block on a full queue"));
                }
                const bool ready = waitWithTimeout(impl.capacity, lock, impl.options.blockTimeout, [&impl] {
                    return !impl.accepting || impl.stats.queued < impl.options.queueCapacity;
                });
                if (!impl.accepting) {
                    return AsyncPublishStatus::STOPPED;
                }
                if (!ready) {
                    return AsyncPublishStatus::TIMEOUT;
                }
            } else if (impl.options.queueFullPolicy == QueueFullPolicy::DROP_NEWEST) {
                ++impl.stats.dropped;
                return AsyncPublishStatus::DROPPED;
            } else {
                return AsyncPublishStatus::QUEUE_FULL;
            }
        }

        sequence = ++impl.nextSequence;
        channel->queue.push_back({std::move(event), std::move(slots), sequence});
        ++impl.stats.queued;
        if (channel->scheduled) {
            // The owning drain task will deliver it.
            ++impl.stats.accepted;
            return AsyncPublishStatus::ACCEPTED;
        }
        channel->scheduled = true;
        generation = ++impl.nextGeneration;
        channel->generation = generation;
    }

    if (impl.submit(type, generation)) {
        std::lock_guard<std::mutex> lock(impl.mutex);
        ++impl.stats.accepted;
        return AsyncPublishStatus::ACCEPTED;
    }

    // Rejected: withdraw this event (unless a misbehaving executor already ran
    // the task), and keep events other publishers queued meanwhile; the next
    // publish schedules them again.
    std::lock_guard<std::mutex> lock(impl.mutex);
    ++impl.stats.executorFailures;
    auto &queue = channel->queue;
    const auto own = std::find_if(queue.begin(), queue.end(),
                                  [sequence](const Impl::Envelope &item) { return item.sequence == sequence; });
    if (own != queue.end()) {
        rejected = std::move(*own);
        queue.erase(own);
        --impl.stats.queued;
    }
    if (channel->scheduled && channel->generation == generation) {
        channel->scheduled = false;
        if (!impl.accepting) {
            // Shut down meanwhile: nobody will schedule the rest again.
            impl.stats.dropped += queue.size();
            impl.stats.queued -= queue.size();
            orphaned.swap(queue);
        } else if (!queue.empty()) {
            impl.maybeStalled = true;
        }
    }
    impl.capacity.notify_all();
    impl.idle.notify_all();
    return AsyncPublishStatus::EXECUTOR_REJECTED;
}

void State::shutdown(ShutdownMode mode)
{
    if (mode == ShutdownMode::DRAIN && DispatchScope::contains(impl_.get())) {
        NOVAINFRA_THROW(std::logic_error("EventBus shutdown cannot drain from a callback"));
    }
    auto &impl = *impl_;
    std::vector<std::deque<Impl::Envelope>> retiredQueues;
    std::unique_lock<std::mutex> lock(impl.mutex);
    impl.accepting = false;
    impl.stats.accepting = false;
    if (mode == ShutdownMode::DISCARD) {
        retiredQueues.reserve(impl.channels.size());
        for (auto &entry : impl.channels) {
            impl.stats.dropped += entry.second->queue.size();
            retiredQueues.emplace_back();
            retiredQueues.back().swap(entry.second->queue);
        }
        impl.stats.queued = 0;
        impl.capacity.notify_all();
        impl.idle.notify_all();
        lock.unlock();
        return;
    }

    impl.capacity.notify_all();
    // Events left behind by an earlier executor rejection have no drain task.
    impl.rescheduleStalled(lock, &retiredQueues);
    impl.idle.wait(lock, [&impl] { return impl.stats.queued == 0 && impl.stats.active == 0; });
    lock.unlock();
}

bool State::accepting() const NOVAINFRA_NOEXCEPT
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->accepting;
}

EventBusStats State::stats() const NOVAINFRA_NOEXCEPT
{
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->stats;
}

}  // namespace detail

EventBus::EventBus(EventBusOptions options) : state_(std::make_shared<detail::State>(std::move(options))) {}
EventBus::~EventBus() NOVAINFRA_NOEXCEPT
{
    if (state_) {
        NOVAINFRA_TRY
        {
            state_->shutdown(ShutdownMode::DISCARD);
        }
        NOVAINFRA_CATCH_ALL_BODY({})
    }
}
void EventBus::shutdown(ShutdownMode mode)
{
    const auto state = state_;
    state->shutdown(mode);
}
bool EventBus::accepting() const NOVAINFRA_NOEXCEPT
{
    return state_->accepting();
}
EventBusStats EventBus::stats() const NOVAINFRA_NOEXCEPT
{
    return state_->stats();
}

}  // namespace eventbus
NOVAINFRA_NAMESPACE_END
