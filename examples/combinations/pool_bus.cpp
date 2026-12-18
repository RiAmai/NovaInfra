#include <novainfra/event_bus/event_bus.h>
#include <novainfra/thread_pool/thread_pool.h>
#include <atomic>
#include <iostream>

int main()
{
    novainfra::threadpool::ThreadPool pool({1, 8, {}, {}});
    novainfra::eventbus::EventBusOptions options;
    options.queueCapacity = 8;
    options.executor = [&pool](auto task) { return pool.tryPost(std::move(task)); };
    novainfra::eventbus::EventBus bus(options);
    std::atomic<int> sum{0};
    auto subscription = bus.subscribe<int>([&](int value) { sum += value; });
    int accepted = 0;
    for (int i = 0; i < 100; ++i)
        if (bus.tryPublishAsync(1) == novainfra::eventbus::AsyncPublishStatus::ACCEPTED)
            ++accepted;
    // Keep both the executor and subscription alive until all callbacks finish.
    bus.shutdown();
    pool.shutdown();
    std::cout << "accepted=" << accepted << " delivered=" << sum << '\n';
    return sum == accepted && bus.stats().queued == 0 ? 0 : 1;
}
