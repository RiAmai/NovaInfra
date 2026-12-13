#include <novainfra/event_bus/event_bus.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <functional>
#include <future>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {
struct Number {
    int value = 0;
};
struct OtherNumber {
    int value = 0;
};
}

using novainfra::eventbus::AsyncPublishStatus;
using novainfra::eventbus::EventBus;
using novainfra::eventbus::EventBusOptions;
using novainfra::eventbus::QueueFullPolicy;
using novainfra::eventbus::ShutdownMode;
using novainfra::eventbus::Subscription;

TEST(EventBus, PublishesTypedEventsInRegistrationOrder)
{
    EventBus bus;
    std::vector<int> values;
    auto first = bus.subscribe<Number>([&](const Number &event) { values.push_back(event.value); });
    auto second = bus.subscribe<Number>([&](const Number &event) { values.push_back(event.value + 1); });
    auto report = bus.publish(Number{41});
    ASSERT_EQ(report.delivered, 2U);
    EXPECT_EQ(values, (std::vector<int>{41, 42}));
    EXPECT_TRUE(first.active());
    EXPECT_TRUE(second.active());
}

TEST(EventBus, SubscriptionIsRaIIAndCancellationIsSafe)
{
    EventBus bus;
    int count = 0;
    auto subscription = bus.subscribe<Number>([&](const Number &) { ++count; });
    subscription.cancel();
    subscription.cancel();
    bus.publish(Number{1});
    EXPECT_EQ(count, 0);
    EXPECT_FALSE(subscription.active());
}

TEST(EventBus, ReentrantPublishPreservesDispatchContext)
{
    EventBus bus;
    int calls = 0;
    auto subscription = bus.subscribe<Number>([&](const Number &event) {
        ++calls;
        if (event.value == 1) {
            bus.publish(Number{2});
        }
    });
    bus.publish(Number{1});
    EXPECT_EQ(calls, 2);
}

TEST(EventBus, CallbackFailureDoesNotStopOtherSubscribers)
{
    EventBusOptions options;
    std::promise<void> reported;
    options.onError = [&](const auto &error) {
        EXPECT_EQ(error.eventType, std::type_index(typeid(Number)));
        reported.set_value();
    };
    EventBus bus(options);
    auto failing = bus.subscribe<Number>([](const Number &) { throw std::runtime_error("failure"); });
    int count = 0;
    auto succeeding = bus.subscribe<Number>([&](const Number &) { ++count; });
    auto report = bus.publish(Number{1});
    EXPECT_EQ(report.failed, 1U);
    EXPECT_EQ(count, 1);
    EXPECT_EQ(reported.get_future().wait_for(std::chrono::seconds(1)), std::future_status::ready);
}

TEST(EventBus, AsyncDispatchUsesExecutorAndPreservesTypeOrder)
{
    std::mutex mutex;
    std::vector<int> values;
    std::vector<std::function<void()>> tasks;
    EventBusOptions options;
    options.executor = [&](std::function<void()> task) {
        std::lock_guard<std::mutex> lock(mutex);
        tasks.push_back(std::move(task));
        return true;
    };
    EventBus bus(options);
    auto subscription = bus.subscribe<Number>([&](const Number &event) {
        std::lock_guard<std::mutex> lock(mutex);
        values.push_back(event.value);
    });
    EXPECT_EQ(bus.publishAsync(Number{1}), AsyncPublishStatus::ACCEPTED);
    EXPECT_EQ(bus.publishAsync(Number{2}), AsyncPublishStatus::ACCEPTED);
    ASSERT_EQ(tasks.size(), 1U);
    auto task = std::move(tasks.front());
    task();
    EXPECT_EQ(values, (std::vector<int>{1, 2}));
}

TEST(EventBus, TryPublishReportsFullQueue)
{
    std::promise<void> release;
    auto gate = release.get_future().share();
    EventBusOptions options;
    options.queueCapacity = 1;
    options.queueFullPolicy = QueueFullPolicy::BLOCK;
    options.executor = [&](std::function<void()> task) {
        std::thread([task = std::move(task)]() mutable { task(); }).detach();
        return true;
    };
    EventBus bus(options);
    auto subscription = bus.subscribe<Number>([gate](const Number &) { gate.wait(); });
    EXPECT_EQ(bus.publishAsync(Number{1}), AsyncPublishStatus::ACCEPTED);
    while (bus.stats().active == 0) {
        std::this_thread::yield();
    }
    EXPECT_EQ(bus.publishAsync(Number{2}), AsyncPublishStatus::ACCEPTED);
    EXPECT_EQ(bus.tryPublishAsync(Number{3}), AsyncPublishStatus::QUEUE_FULL);
    release.set_value();
    bus.shutdown();
}

TEST(EventBus, QueueCapacityIsSharedAcrossEventTypes)
{
    std::vector<std::function<void()>> tasks;
    EventBusOptions options;
    options.queueCapacity = 1;
    options.queueFullPolicy = QueueFullPolicy::REJECT;
    options.executor = [&tasks](std::function<void()> task) {
        tasks.push_back(std::move(task));
        return true;
    };
    EventBus bus(options);
    auto numberSubscription = bus.subscribe<Number>([](const Number &) {});
    auto otherSubscription = bus.subscribe<OtherNumber>([](const OtherNumber &) {});

    EXPECT_EQ(bus.publishAsync(Number{1}), AsyncPublishStatus::ACCEPTED);
    EXPECT_EQ(bus.publishAsync(OtherNumber{2}), AsyncPublishStatus::QUEUE_FULL);
    ASSERT_EQ(tasks.size(), 1U);
    tasks.front()();
    EXPECT_EQ(bus.stats().queued, 0U);
}

TEST(EventBus, ShutdownRejectsNewEvents)
{
    EventBus bus;
    bus.shutdown();
    EXPECT_FALSE(bus.accepting());
    EXPECT_EQ(bus.publishAsync(Number{1}), AsyncPublishStatus::STOPPED);
}

TEST(EventBus, ShutdownRejectsSynchronousPublish)
{
    EventBus bus;
    int count = 0;
    auto subscription = bus.subscribe<Number>([&](const Number &) { ++count; });
    bus.shutdown();
    EXPECT_THROW(bus.publish(Number{1}), std::runtime_error);
    EXPECT_EQ(count, 0);
}

TEST(EventBus, NestedCrossBusDrainShutdownFailsFast)
{
    std::promise<void> callbackFinished;
    auto finished = callbackFinished.get_future();

    EventBusOptions options;
    options.executor = [&](std::function<void()> task) {
        std::thread([task = std::move(task)]() mutable { task(); }).detach();
        return true;
    };
    EventBus busA(options);
    EventBus busB;
    auto bSubscription = busB.subscribe<Number>([&](const Number &) {
        EXPECT_THROW(busA.shutdown(), std::logic_error);
        callbackFinished.set_value();
    });
    auto aSubscription = busA.subscribe<Number>([&](const Number &event) { busB.publish(event); });
    EXPECT_EQ(busA.publishAsync(Number{1}), AsyncPublishStatus::ACCEPTED);
    EXPECT_EQ(finished.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    busA.shutdown();
    busB.shutdown();
}

TEST(EventBus, DiscardAndExecutorRejectionReleasePayloadOutsideMutex)
{
    for (bool reject : {false, true}) {
        EventBusOptions options;
        options.executor = [reject](auto) { return !reject; };
        EventBus bus(options);
        bool released = false;
        auto subscription = bus.subscribe<std::shared_ptr<int>>([](const auto &) {});
        auto payload = std::shared_ptr<int>(new int(1), [&](int *p) {
            (void)bus.stats();
            released = true;
            delete p;
        });
        bus.publishAsync(std::move(payload));
        bus.shutdown(ShutdownMode::DISCARD);
        EXPECT_TRUE(released);
    }
}

TEST(EventBus, PruningCancelledCallbackReleasesCaptureOutsideMutex)
{
    EventBus bus;
    bool released = false;
    auto payload = std::shared_ptr<int>(new int(1), [&](int *p) {
        (void)bus.stats();
        released = true;
        delete p;
    });
    auto subscription = bus.subscribe<Number>([payload = std::move(payload)](const auto &) {});
    subscription.cancel();
    bus.publish(Number{});
    EXPECT_TRUE(released);
}

TEST(EventBus, ConsecutiveAsyncPayloadCleanupCanReenterStats)
{
    std::function<void()> drain;
    EventBusOptions options;
    options.executor = [&](auto task) {
        drain = std::move(task);
        return true;
    };
    EventBus bus(options);
    int released = 0;
    auto subscription = bus.subscribe<std::shared_ptr<int>>([](const auto &) {});
    for (int i = 0; i < 2; ++i) {
        bus.publishAsync(std::shared_ptr<int>(new int(i), [&](int *p) {
            (void)bus.stats();
            ++released;
            delete p;
        }));
    }
    drain();
    EXPECT_EQ(released, 2);
    EXPECT_EQ(bus.stats().delivered, 2U);
}


TEST(EventBus, SynchronousCallbackMayDestroyOwningBus)
{
    auto bus = std::make_unique<EventBus>();
    int calls = 0;
    auto first = bus->subscribe<Number>([&](const Number &) { bus.reset(); });
    auto second = bus->subscribe<Number>([&](const Number &) { ++calls; });
    const auto report = bus->publish(Number{1});
    EXPECT_EQ(bus, nullptr);
    EXPECT_EQ(report.delivered, 2U);
    EXPECT_EQ(calls, 1);
}

TEST(EventBus, ErrorHandlerMayDestroyOwningBus)
{
    std::unique_ptr<EventBus> bus;
    EventBusOptions options;
    options.onError = [&](const auto &) { bus.reset(); };
    bus = std::make_unique<EventBus>(std::move(options));
    auto first = bus->subscribe<Number>([](const Number &) { throw std::runtime_error("failure"); });
    int calls = 0;
    auto second = bus->subscribe<Number>([&](const Number &) { ++calls; });
    const auto report = bus->publish(Number{1});
    EXPECT_EQ(bus, nullptr);
    EXPECT_EQ(report.failed, 1U);
    EXPECT_EQ(report.delivered, 1U);
    EXPECT_EQ(calls, 1);
}

TEST(EventBus, InlineExecutorCallbackMayDestroyOwningBus)
{
    for (bool nonblocking : {false, true}) {
        EventBusOptions options;
        options.executor = [](auto task) {
            task();
            return false;
        };
        auto bus = std::make_unique<EventBus>(std::move(options));
        auto subscription = bus->subscribe<Number>([&](const Number &) { bus.reset(); });
        const auto status = nonblocking ? bus->tryPublishAsync(Number{1}) : bus->publishAsync(Number{1});
        EXPECT_EQ(status, AsyncPublishStatus::EXECUTOR_REJECTED);
        EXPECT_EQ(bus, nullptr);
    }
}


namespace {
// Executor that stores tasks for the test to run; `accept` decides whether
// calls are accepted and `duringCall` runs once inside the next call.
struct ManualExecutor {
    std::mutex mutex;
    std::deque<std::function<void()>> tasks;
    bool accept = true;
    std::function<void()> duringCall;

    EventBusOptions options()
    {
        EventBusOptions result;
        result.executor = [this](std::function<void()> task) {
            std::function<void()> hook;
            std::swap(hook, duringCall);
            if (hook) {
                hook();
            }
            std::lock_guard<std::mutex> lock(mutex);
            if (!accept) {
                return false;
            }
            tasks.push_back(std::move(task));
            return true;
        };
        return result;
    }
    void setAccept(bool value)
    {
        std::lock_guard<std::mutex> lock(mutex);
        accept = value;
    }
    std::size_t size()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return tasks.size();
    }
    bool runOne()
    {
        std::function<void()> task;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (tasks.empty()) {
                return false;
            }
            task = std::move(tasks.front());
            tasks.pop_front();
        }
        task();
        return true;
    }
    void runAll()
    {
        while (runOne()) {
        }
    }
};
}  // namespace

TEST(EventBus, DefaultQueueFullPolicyRejects)
{
    ManualExecutor executor;
    auto options = executor.options();
    options.queueCapacity = 1;
    EventBus bus(options);
    auto subscription = bus.subscribe<Number>([](const Number &) {});
    EXPECT_EQ(bus.publishAsync(Number{1}), AsyncPublishStatus::ACCEPTED);
    const auto start = std::chrono::steady_clock::now();
    EXPECT_EQ(bus.publishAsync(Number{2}), AsyncPublishStatus::QUEUE_FULL);
    EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(1));
    executor.runAll();
}

TEST(EventBus, BlockingPublishTimesOut)
{
    ManualExecutor executor;
    auto options = executor.options();
    options.queueCapacity = 1;
    options.queueFullPolicy = QueueFullPolicy::BLOCK;
    options.blockTimeout = std::chrono::milliseconds(50);
    EventBus bus(options);
    auto subscription = bus.subscribe<Number>([](const Number &) {});
    EXPECT_EQ(bus.publishAsync(Number{1}), AsyncPublishStatus::ACCEPTED);
    const auto start = std::chrono::steady_clock::now();
    EXPECT_EQ(bus.publishAsync(Number{2}), AsyncPublishStatus::TIMEOUT);
    EXPECT_GE(std::chrono::steady_clock::now() - start, std::chrono::milliseconds(40));
    EXPECT_EQ(bus.stats().accepted, 1U);
    executor.runAll();
}

TEST(EventBus, BlockingPublishWakesWhenSpaceFrees)
{
    ManualExecutor executor;
    auto options = executor.options();
    options.queueCapacity = 1;
    options.queueFullPolicy = QueueFullPolicy::BLOCK;
    options.blockTimeout = novainfra::eventbus::kWaitForever;
    EventBus bus(options);
    std::mutex mutex;
    std::vector<int> values;
    auto subscription = bus.subscribe<Number>([&](const Number &event) {
        std::lock_guard<std::mutex> lock(mutex);
        values.push_back(event.value);
    });
    EXPECT_EQ(bus.publishAsync(Number{1}), AsyncPublishStatus::ACCEPTED);
    auto blocked = std::async(std::launch::async, [&] { return bus.publishAsync(Number{2}); });
    EXPECT_EQ(blocked.wait_for(std::chrono::milliseconds(50)), std::future_status::timeout);
    executor.runAll();
    EXPECT_EQ(blocked.get(), AsyncPublishStatus::ACCEPTED);
    executor.runAll();
    EXPECT_EQ(values, (std::vector<int>{1, 2}));
}

TEST(EventBus, RejectionKeepsEventsAcceptedMeanwhileAndRetriesOnNextPublish)
{
    ManualExecutor executor;
    EventBus bus(executor.options());
    std::vector<int> values;
    auto subscription = bus.subscribe<Number>([&](const Number &event) { values.push_back(event.value); });

    // While publish(1) is being rejected, another producer's publish(2) is accepted.
    executor.accept = false;
    executor.duringCall = [&] { EXPECT_EQ(bus.publishAsync(Number{2}), AsyncPublishStatus::ACCEPTED); };
    EXPECT_EQ(bus.publishAsync(Number{1}), AsyncPublishStatus::EXECUTOR_REJECTED);
    auto stats = bus.stats();
    EXPECT_EQ(stats.accepted, 1U);
    EXPECT_EQ(stats.queued, 1U);
    EXPECT_EQ(stats.dropped, 0U);
    EXPECT_EQ(stats.executorFailures, 1U);

    executor.setAccept(true);
    EXPECT_EQ(bus.publishAsync(Number{3}), AsyncPublishStatus::ACCEPTED);
    ASSERT_EQ(executor.size(), 1U);
    executor.runAll();
    EXPECT_EQ(values, (std::vector<int>{2, 3}));
    stats = bus.stats();
    EXPECT_EQ(stats.accepted, 2U);
    EXPECT_EQ(stats.delivered, 2U);
    EXPECT_EQ(stats.queued, 0U);
}

TEST(EventBus, StrandedEventsAreRescheduledByNextPublishOfAnyType)
{
    ManualExecutor executor;
    auto options = executor.options();
    options.queueCapacity = 2;
    EventBus bus(options);
    std::vector<int> values;
    auto numbers = bus.subscribe<Number>([&](const Number &event) { values.push_back(event.value); });
    auto others = bus.subscribe<OtherNumber>([&](const OtherNumber &event) { values.push_back(-event.value); });

    executor.accept = false;
    executor.duringCall = [&] { EXPECT_EQ(bus.publishAsync(Number{2}), AsyncPublishStatus::ACCEPTED); };
    EXPECT_EQ(bus.publishAsync(Number{1}), AsyncPublishStatus::EXECUTOR_REJECTED);
    EXPECT_EQ(bus.stats().queued, 1U);

    // No more Number events are published; an OtherNumber publish retries the
    // stranded Number channel, so it cannot occupy the shared capacity forever.
    executor.setAccept(true);
    EXPECT_EQ(bus.publishAsync(OtherNumber{3}), AsyncPublishStatus::ACCEPTED);
    EXPECT_EQ(executor.size(), 2U);
    executor.runAll();
    EXPECT_EQ(values, (std::vector<int>{2, -3}));
    EXPECT_EQ(bus.stats().queued, 0U);
}

TEST(EventBus, StrandedEventsStayQueuedWhileExecutorKeepsRejecting)
{
    ManualExecutor executor;
    EventBus bus(executor.options());
    std::vector<int> values;
    auto numbers = bus.subscribe<Number>([&](const Number &event) { values.push_back(event.value); });
    auto others = bus.subscribe<OtherNumber>([&](const OtherNumber &event) { values.push_back(-event.value); });

    executor.accept = false;
    executor.duringCall = [&] { bus.publishAsync(Number{2}); };
    EXPECT_EQ(bus.publishAsync(Number{1}), AsyncPublishStatus::EXECUTOR_REJECTED);
    EXPECT_EQ(bus.publishAsync(OtherNumber{3}), AsyncPublishStatus::EXECUTOR_REJECTED);
    auto stats = bus.stats();
    EXPECT_EQ(stats.queued, 1U);
    EXPECT_EQ(stats.dropped, 0U);

    executor.setAccept(true);
    EXPECT_EQ(bus.publishAsync(OtherNumber{4}), AsyncPublishStatus::ACCEPTED);
    executor.runAll();
    EXPECT_EQ(values, (std::vector<int>{2, -4}));
}

TEST(EventBus, DrainShutdownReschedulesOrDropsStrandedEvents)
{
    for (bool acceptLater : {true, false}) {
        ManualExecutor executor;
        EventBus bus(executor.options());
        std::atomic<int> delivered{0};
        auto subscription = bus.subscribe<Number>([&](const Number &) { ++delivered; });
        executor.accept = false;
        executor.duringCall = [&] { bus.publishAsync(Number{2}); };
        EXPECT_EQ(bus.publishAsync(Number{1}), AsyncPublishStatus::EXECUTOR_REJECTED);
        executor.setAccept(acceptLater);

        std::atomic<bool> stopping{false};
        std::thread driver([&] {
            while (!stopping.load()) {
                executor.runAll();
                std::this_thread::yield();
            }
        });
        bus.shutdown(ShutdownMode::DRAIN);
        stopping = true;
        driver.join();
        const auto stats = bus.stats();
        EXPECT_EQ(stats.queued, 0U);
        EXPECT_EQ(delivered.load(), acceptLater ? 1 : 0);
        EXPECT_EQ(stats.dropped, acceptLater ? 0U : 1U);
    }
}

TEST(EventBus, DrainTaskYieldsAfterMaxDrainBatch)
{
    ManualExecutor executor;
    auto options = executor.options();
    options.maxDrainBatch = 2;
    EventBus bus(options);
    std::vector<int> values;
    auto subscription = bus.subscribe<Number>([&](const Number &event) { values.push_back(event.value); });
    for (int i = 0; i < 5; ++i) {
        EXPECT_EQ(bus.publishAsync(Number{i}), AsyncPublishStatus::ACCEPTED);
    }
    ASSERT_EQ(executor.size(), 1U);
    std::vector<std::uint64_t> deliveredPerTask;
    for (;;) {
        const auto before = bus.stats().delivered;
        if (!executor.runOne()) {
            break;
        }
        deliveredPerTask.push_back(bus.stats().delivered - before);
    }
    EXPECT_EQ(deliveredPerTask, (std::vector<std::uint64_t>{2, 2, 1}));
    EXPECT_EQ(values, (std::vector<int>{0, 1, 2, 3, 4}));
}

TEST(EventBus, DrainBatchLetsOtherEventTypesRun)
{
    ManualExecutor executor;
    auto options = executor.options();
    options.maxDrainBatch = 1;
    EventBus bus(options);
    std::vector<int> values;
    auto numbers = bus.subscribe<Number>([&](const Number &event) { values.push_back(event.value); });
    auto others = bus.subscribe<OtherNumber>([&](const OtherNumber &event) { values.push_back(-event.value); });
    for (int i = 1; i <= 3; ++i) {
        bus.publishAsync(Number{i});
    }
    bus.publishAsync(OtherNumber{1});
    executor.runAll();
    // The FIFO executor interleaves the busy Number channel with OtherNumber.
    EXPECT_EQ(values, (std::vector<int>{1, -1, 2, 3}));
}

TEST(EventBus, RejectedHandoffKeepsDrainingInPlace)
{
    ManualExecutor executor;
    auto options = executor.options();
    options.maxDrainBatch = 1;
    EventBus bus(options);
    std::vector<int> values;
    auto subscription = bus.subscribe<Number>([&](const Number &event) { values.push_back(event.value); });
    for (int i = 0; i < 3; ++i) {
        bus.publishAsync(Number{i});
    }
    executor.setAccept(false);
    EXPECT_TRUE(executor.runOne());
    EXPECT_EQ(values, (std::vector<int>{0, 1, 2}));
    const auto stats = bus.stats();
    EXPECT_EQ(stats.executorFailures, 2U);
    EXPECT_EQ(stats.dropped, 0U);
    EXPECT_EQ(stats.queued, 0U);
}

TEST(EventBus, InlineExecutorHandoffDoesNotRecurse)
{
    int depth = 0;
    int maxDepth = 0;
    EventBusOptions options;
    options.maxDrainBatch = 1;
    options.executor = [&](std::function<void()> task) {
        ++depth;
        maxDepth = std::max(maxDepth, depth);
        task();
        --depth;
        return true;
    };
    EventBus bus(options);
    int count = 0;
    auto subscription = bus.subscribe<Number>([&](const Number &event) {
        ++count;
        if (event.value < 200) {
            bus.publishAsync(Number{event.value + 1});
        }
    });
    EXPECT_EQ(bus.publishAsync(Number{0}), AsyncPublishStatus::ACCEPTED);
    EXPECT_EQ(count, 201);
    EXPECT_LE(maxDepth, 2);
}

TEST(EventBus, CancelWaitsForRunningCallback)
{
    EventBus bus;
    std::promise<void> entered;
    std::promise<void> release;
    auto gate = release.get_future().share();
    std::atomic<bool> finished{false};
    auto subscription = bus.subscribe<Number>([&](const Number &) {
        entered.set_value();
        gate.wait();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        finished = true;
    });
    std::thread publisher([&] { bus.publish(Number{1}); });
    entered.get_future().wait();

    auto cancelled = std::async(std::launch::async, [&] {
        subscription.cancel();
        return finished.load();
    });
    EXPECT_EQ(cancelled.wait_for(std::chrono::milliseconds(50)), std::future_status::timeout);
    release.set_value();
    EXPECT_TRUE(cancelled.get());
    publisher.join();
    EXPECT_EQ(bus.publish(Number{2}).delivered, 0U);
}

TEST(EventBus, CancelFromOwnCallbackDoesNotWait)
{
    // Synchronous dispatch.
    {
        EventBus bus;
        int calls = 0;
        Subscription subscription;
        subscription = bus.subscribe<Number>([&](const Number &) {
            ++calls;
            subscription.cancel();
        });
        EXPECT_EQ(bus.publish(Number{1}).delivered, 1U);
        EXPECT_EQ(bus.publish(Number{2}).delivered, 0U);
        EXPECT_EQ(calls, 1);
    }
    // Asynchronous dispatch, including a nested synchronous publish.
    {
        ManualExecutor executor;
        EventBus bus(executor.options());
        int calls = 0;
        Subscription subscription;
        subscription = bus.subscribe<Number>([&](const Number &event) {
            ++calls;
            if (event.value == 1) {
                bus.publish(Number{2});
            } else {
                subscription.cancel();
            }
        });
        bus.publishAsync(Number{1});
        bus.publishAsync(Number{3});
        executor.runAll();
        EXPECT_EQ(calls, 2);
        EXPECT_FALSE(subscription.active());
    }
}

TEST(EventBus, CancelledCaptureCanBeDestroyedSafelyUnderConcurrentPublish)
{
    // A subscriber object destroyed right after cancel() must never be
    // touched by a callback that was already running.
    struct Subscriber {
        std::atomic<int> alive{1};
        std::atomic<int> calls{0};
    };
    EventBus bus;
    std::atomic<bool> stop{false};
    std::vector<std::thread> publishers;
    for (int i = 0; i < 4; ++i) {
        publishers.emplace_back([&] {
            while (!stop.load()) {
                bus.publish(Number{1});
            }
        });
    }
    for (int round = 0; round < 200; ++round) {
        auto subscriber = std::make_unique<Subscriber>();
        auto subscription = bus.subscribe<Number>([target = subscriber.get()](const Number &) {
            EXPECT_EQ(target->alive.load(), 1);
            ++target->calls;
        });
        std::this_thread::yield();
        subscription.cancel();
        subscriber->alive = 0;
        subscriber.reset();
    }
    stop = true;
    for (auto &thread : publishers) {
        thread.join();
    }
}

TEST(EventBus, AccountingStaysConsistentWithFlakyExecutor)
{
    // accepted == delivered + dropped after a DRAIN shutdown, no matter how
    // scheduling attempts interleave with rejections.
    std::mutex mutex;
    std::deque<std::function<void()>> tasks;
    std::atomic<std::uint64_t> calls{0};
    std::atomic<bool> running{true};
    EventBusOptions options;
    options.queueCapacity = 64;
    options.maxDrainBatch = 4;
    options.executor = [&](std::function<void()> task) {
        if (calls.fetch_add(1) % 3 == 0) {
            return false;
        }
        std::lock_guard<std::mutex> lock(mutex);
        tasks.push_back(std::move(task));
        return true;
    };
    EventBus bus(options);
    std::atomic<std::uint64_t> received{0};
    auto numbers = bus.subscribe<Number>([&](const Number &) { ++received; });
    auto others = bus.subscribe<OtherNumber>([&](const OtherNumber &) { ++received; });

    std::vector<std::thread> workers;
    for (int i = 0; i < 2; ++i) {
        workers.emplace_back([&] {
            while (running.load()) {
                std::function<void()> task;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    if (!tasks.empty()) {
                        task = std::move(tasks.front());
                        tasks.pop_front();
                    }
                }
                if (task) {
                    task();
                } else {
                    std::this_thread::yield();
                }
            }
        });
    }
    std::atomic<std::uint64_t> accepted{0};
    std::vector<std::thread> publishers;
    for (int i = 0; i < 4; ++i) {
        publishers.emplace_back([&, i] {
            for (int n = 0; n < 2000; ++n) {
                const auto status =
                    (i % 2 == 0) ? bus.publishAsync(Number{n}) : bus.publishAsync(OtherNumber{n});
                if (status == AsyncPublishStatus::ACCEPTED) {
                    ++accepted;
                }
            }
        });
    }
    for (auto &thread : publishers) {
        thread.join();
    }
    bus.shutdown(ShutdownMode::DRAIN);
    running = false;
    for (auto &thread : workers) {
        thread.join();
    }
    const auto stats = bus.stats();
    EXPECT_EQ(stats.accepted, accepted.load());
    EXPECT_EQ(stats.delivered, received.load());
    EXPECT_EQ(stats.accepted, stats.delivered + stats.dropped);
    EXPECT_EQ(stats.queued, 0U);
    EXPECT_EQ(stats.active, 0U);
}

TEST(EventBus, ShutdownDrainDoesNotDeadlockWhenRacingWithRescheduleStalled)
{
    std::promise<void> inFirstSubmit;
    std::promise<void> finishFirstSubmit;
    auto finishFirstFuture = finishFirstSubmit.get_future().share();
    std::promise<void> inRescheduleSubmit;
    std::promise<void> allowSubmitReturn;
    auto releaseFuture = allowSubmitReturn.get_future().share();

    std::atomic<int> phase{0};
    EventBusOptions raceOptions;
    raceOptions.executor = [&](std::function<void()>) {
        const int p = ++phase;
        if (p == 1) {
            inFirstSubmit.set_value();
            finishFirstFuture.wait();
            return false;  // reject first submit after second event was queued -> stalled!
        }
        if (p == 2) {
            // Inside rescheduleStalled() called from enqueue().
            inRescheduleSubmit.set_value();
            releaseFuture.wait();
            return false;  // reject after shutdown(DRAIN) already started waiting!
        }
        return false;
    };

    EventBus bus(raceOptions);
    auto sub = bus.subscribe<Number>([](const Number &) {});

    // Thread A triggers call 1 and pauses in submit() with channel.scheduled == true.
    std::thread pub1([&] { EXPECT_EQ(bus.publishAsync(Number{1}), AsyncPublishStatus::EXECUTOR_REJECTED); });
    ASSERT_EQ(inFirstSubmit.get_future().wait_for(std::chrono::seconds(5)), std::future_status::ready);

    // Queue event 2 while channel.scheduled == true -> immediately ACCEPTED.
    EXPECT_EQ(bus.publishAsync(Number{2}), AsyncPublishStatus::ACCEPTED);

    // Let call 1 reject: event 1 is withdrawn, event 2 remains stranded (maybeStalled == true).
    finishFirstSubmit.set_value();
    pub1.join();

    // Thread B calls publishAsync -> enters rescheduleStalled(lock, nullptr) -> pauses in call 2.
    std::thread pub3([&] { EXPECT_EQ(bus.publishAsync(Number{3}), AsyncPublishStatus::STOPPED); });
    ASSERT_EQ(inRescheduleSubmit.get_future().wait_for(std::chrono::seconds(5)), std::future_status::ready);

    // Thread C calls shutdown(DRAIN) while pub3 is inside rescheduleStalled().
    std::promise<void> shutdownDone;
    auto shutdownFuture = shutdownDone.get_future();
    std::thread stopper([&] {
        bus.shutdown(ShutdownMode::DRAIN);
        shutdownDone.set_value();
    });

    // Give stopper time to enter idle.wait(), then let call 2 fail.
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    allowSubmitReturn.set_value();

    ASSERT_EQ(shutdownFuture.wait_for(std::chrono::seconds(5)), std::future_status::ready);
    pub3.join();
    stopper.join();

    const auto stats = bus.stats();
    EXPECT_EQ(stats.queued, 0U);
    EXPECT_EQ(stats.active, 0U);
    EXPECT_EQ(stats.accepted, stats.delivered + stats.dropped);
}
