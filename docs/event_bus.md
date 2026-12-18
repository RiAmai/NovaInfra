# NovaInfra EventBus Module

**English** | [简体中文](event_bus.zh-CN.md)

`NovaInfra::EventBus` is a type-safe, in-process event dispatcher. It creates no workers of its own.
Asynchronous events run on the scheduler injected through `EventBusOptions::executor`, which can be
`NovaInfra::ThreadPool` or an executor the application already has.

## Module architecture

```mermaid
flowchart LR
    Publisher[Publisher]
    API[EventBus typed API]
    State[Shared State]
    Channel[Channel per type_index]
    Snapshot[Subscriber snapshot]
    Sync[Synchronous callbacks]
    Queue[Async FIFO lane]
    Executor[External executor]
    Error[Error handling and stats]

    Publisher --> API --> State --> Channel
    Channel --> Snapshot
    Snapshot --> Sync
    Snapshot --> Queue --> Executor
    Sync --> Error
    Executor --> Error
```

The public template API of `EventBus` maps each event type to a `type_index` and stores
subscriptions as type-erased payloads and callbacks. Each event type has its own Channel holding the
subscriber list, the async queue and the scheduling flag, so different event types can be processed
in parallel while events of one type stay in FIFO order.

### Component responsibilities and data flow

- `EventBus` handles template type checking, the publish entry points and lifecycle management.
- `Subscription` holds a shared Slot. Destruction or `cancel()` clears the Slot's active flag and waits for callbacks of that subscription running on other threads to finish; the callback path only does two atomic counter updates and does not take the bus lock.
- `State` guards Channels, queues, statistics and the shutdown state. Publishing copies the subscriber snapshot, and callbacks run after the internal lock is released.
- Synchronous publishing calls the callbacks in the snapshot one by one on the publishing thread. Asynchronous publishing wraps the payload and the snapshot into a task and hands it to the injected executor.
- The executor receives tasks of type `EventTask`; EventBus does not require it to be a ThreadPool.

### Concurrency, lifecycle and failure handling

The async queue capacity counts only waiting events, not callbacks that are running. `EventBusOptions`
decides what happens when the queue is full: reject immediately (the default), block with a timeout, or
drop the new event. An async event fixes its subscriber snapshot when it is queued, so subscribers added
after that do not receive it.

At most one drain task owns a Channel at a time (identified by an increasing sequence number; stale
tasks return immediately). A drain task processes at most `maxDrainBatch` events in a row and then hands
the Channel to a new executor task, so other event types and other tasks also get a worker. If the
executor rejects the handoff, the current task keeps draining and no event is lost.

Shutdown first stops accepting new events. `DRAIN` keeps accepted events and waits for the Channels to
empty; `DISCARD` clears tasks that have not run yet. Callback exceptions during shutdown go to `onError`
and do not affect other subscribers of the same event. A bus callback must not call a blocking
`shutdown(DRAIN)` on the same bus, or it would wait for itself.

### Dependency boundaries

EventBus depends on `NovaInfra::Core` and the threads library; the application injects the executor.
It does not depend on ThreadPool, Logger or StateMachine. The application may call those modules from
event callbacks, and it owns and manages how they are combined.

## Quick start

```cpp
#include <novainfra/event_bus/event_bus.h>

struct UserCreated { int id = 0; };

int main()
{
    novainfra::eventbus::EventBus bus;
    int received = 0;
    auto subscription = bus.subscribe<UserCreated>([&received](const UserCreated &event) {
        received = event.id;
    });
    auto report = bus.publish(UserCreated{7});
    return report.delivered == 1 && received == 7 ? 0 : 1;
}
```

The subscription handle is a move-only RAII object; destroying it or calling `cancel()` unsubscribes.
Publishing runs the subscriber snapshot in registration order, and callbacks do not run under the bus's
internal lock. Once `cancel()` returns, no new callback starts and any callback of that subscription
running on another thread has finished, so the objects the callback captured can be destroyed right away:

```cpp
class Listener {
public:
    explicit Listener(EventBus &bus)
        : subscription_(bus.subscribe<UserCreated>([this](const UserCreated &e) { onCreated(e); })) {}
    // ~Subscription() waits for a running onCreated() to finish before this is destroyed.
    // Declare the subscription as the last member so that it is destroyed first.
private:
    void onCreated(const UserCreated &);
    Subscription subscription_;
};
```

Calling `cancel()` from the subscription's own callback returns immediately and does not wait for
itself. If the subscription's callback also takes some lock, do not call `cancel()` while holding that
lock, or it will deadlock.

A synchronous callback or an error handler may destroy the bus it belongs to; the current publish call
keeps the internal state alive and finishes running the existing subscriber snapshot.

## Asynchronous publishing and backpressure

```cpp
#include <novainfra/event_bus/event_bus.h>
#include <novainfra/thread_pool/thread_pool.h>
#include <utility>

struct UserCreated { int id = 0; };

int main()
{
    using namespace novainfra::eventbus;
    novainfra::threadpool::ThreadPool pool({4, 1024, {}, {}});
    EventBusOptions options;
    options.queueCapacity = 256;
    options.executor = [&pool](EventTask task) { return pool.tryPost(std::move(task)); };
    EventBus bus(options);
    auto subscription = bus.subscribe<UserCreated>([](const UserCreated &) {});

    auto status = bus.publishAsync(UserCreated{8});
    auto immediate = bus.tryPublishAsync(UserCreated{9});
    bus.shutdown(ShutdownMode::DRAIN);
    pool.shutdown();
    return status == AsyncPublishStatus::ACCEPTED && immediate == AsyncPublishStatus::ACCEPTED &&
           bus.stats().delivered == 2 ? 0 : 1;
}
```

The queue capacity counts all pending events, not callbacks that are running. `QueueFullPolicy`
defaults to `REJECT`: when the queue is full it returns `QUEUE_FULL` at once and the caller decides
whether to retry, degrade or drop. `BLOCK` waits at most `blockTimeout` (default 5 seconds;
`kWaitForever` waits indefinitely) and returns `TIMEOUT` when it expires. Blocking on an executor worker
can occupy the worker a drain task needs, so BLOCK is not recommended inside thread pool tasks.
`DROP_NEWEST` drops the new event and returns `DROPPED`. `tryPublishAsync` never blocks.

| Return value | Meaning |
| --- | --- |
| `ACCEPTED` | The event was accepted and will be delivered (or counted as dropped on a `DISCARD` shutdown) |
| `NO_SUBSCRIBERS` / `NO_EXECUTOR` / `STOPPED` | Not accepted |
| `QUEUE_FULL` / `TIMEOUT` / `DROPPED` | Backpressure, not accepted |
| `EXECUTOR_REJECTED` | The executor rejected the drain task; this event was not accepted |

`ACCEPTED` is returned only when the executor accepted the drain task (or a drain task already owns that
type). When the executor rejects it, the event of this publish is withdrawn from the queue; events other
threads had accepted in the meantime stay queued, and the next `publishAsync` of any type or
`shutdown(DRAIN)` submits a drain task again. `stats().accepted` counts only events that returned
`ACCEPTED`; `delivered`/`failed` count callback invocations, so an event with several subscribers is
counted several times.

Each event type has its own FIFO lane, and different event types can run in parallel. An async event
takes its subscriber snapshot when it is queued, so subscribers added later do not receive events that
are already queued.

## Errors and shutdown

A callback exception does not affect other subscribers of the same event. `EventBusOptions::onError`
receives the event type, the subscription ID and the `exception_ptr`; without a handler, a diagnostic is
written to `stderr`, and statistics are kept as usual.

`shutdown(DRAIN)` stops accepting new submissions and drains accepted events; `shutdown(DISCARD)` drops
events that have not started. After shutdown, synchronous `publish` throws `std::runtime_error` and async
publishing returns `STOPPED`. Calling `shutdown(DRAIN)` on a bus from one of its own callbacks is not
allowed, including nested calls through another bus; it throws `std::logic_error`.

`shutdown(DRAIN)` waits for the async queue to empty. Production code should call it explicitly before
destroying the external executor, and make sure the executor lives through the whole shutdown. If the
queue still holds events the executor previously refused to schedule, `shutdown(DRAIN)` resubmits them
once; if that is rejected again, the events are dropped and counted as dropped instead of waiting forever.

The bus does not provide string topics, persistence, replay or cross-process transport. If you need
them, implement serialization at the boundary and connect a message broker.

## Build and test

```bash
cmake --preset linux-ninja-debug
cmake --build --preset build-linux-ninja-debug -j2
ctest --test-dir build/linux-ninja-debug -R '^EventBus' --output-on-failure
```

Build the benchmarks with `-DNOVAINFRA_EVENT_BUS_BUILD_BENCHMARKS=ON`.

Async delivery counters are updated only after all callbacks of an event have finished, so `stats()`
may not yet include the current event while its callbacks run; the counts are complete after draining.
Queue drops, executor rejections and subscription cleanup release user payloads and callback captures
outside the lock.

The benchmarks cover synchronous publishing with 1 and 8 subscribers. With the ThreadPool module
enabled, they also measure async CPU-bound callbacks at capacities 8 and 1024 under all three
backpressure policies, and report accepted-event throughput, rejected/dropped counts, per-event latency
and peak process RSS.
