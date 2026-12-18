#include <novainfra/event_bus/event_bus.h>
#include <novainfra/thread_pool/thread_pool.h>
#include <gtest/gtest.h>
#include <future>
#include <vector>

TEST(PoolBus, RejectsOverloadAndDrainsAcceptedEventsInOrder)
{
    using namespace novainfra::eventbus;
    using namespace std::chrono_literals;
    std::vector<int> received;
    std::promise<void> running, release;
    auto gate = release.get_future().share();
    novainfra::threadpool::ThreadPool pool({1, 1, {}, {}});
    EventBusOptions options;
    options.queueCapacity = 2;
    options.executor = [&pool](auto task) { return pool.tryPost(std::move(task)); };
    EventBus bus(options);
    auto subscription = bus.subscribe<int>([&received](int value) { received.push_back(value); });

    // Occupy the worker and its sole waiting slot to force executor rejection.
    pool.post([&running, gate] {
        running.set_value();
        gate.wait_for(5s);
    });
    ASSERT_EQ(running.get_future().wait_for(5s), std::future_status::ready);
    ASSERT_TRUE(pool.tryPost([] {}));
    EXPECT_EQ(bus.tryPublishAsync(0), AsyncPublishStatus::EXECUTOR_REJECTED);
    release.set_value();
    pool.waitIdle();

    // Hold the worker until the bus queue is full, independently of task timing.
    std::promise<void> resume, occupied;
    auto secondGate = resume.get_future().share();
    pool.post([&occupied, secondGate] {
        occupied.set_value();
        secondGate.wait_for(5s);
    });
    EXPECT_EQ(occupied.get_future().wait_for(5s), std::future_status::ready);
    EXPECT_EQ(bus.tryPublishAsync(1), AsyncPublishStatus::ACCEPTED);
    EXPECT_EQ(bus.tryPublishAsync(2), AsyncPublishStatus::ACCEPTED);
    EXPECT_EQ(bus.tryPublishAsync(3), AsyncPublishStatus::QUEUE_FULL);
    resume.set_value();
    bus.shutdown();
    pool.shutdown();
    EXPECT_EQ(received, (std::vector<int>{1, 2}));
    EXPECT_EQ(bus.stats().executorFailures, 1u);
    EXPECT_EQ(bus.stats().dropped, 0u);
    EXPECT_EQ(bus.stats().queued, 0u);
    EXPECT_EQ(bus.tryPublishAsync(3), AsyncPublishStatus::STOPPED);
}
