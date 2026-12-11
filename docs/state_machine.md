# NovaInfra StateMachine Module

**English** | [简体中文](state_machine.zh-CN.md)

`NovaInfra::StateMachine` is based on Boost.SML and supports typed events, compile-time transition tables, hierarchical states, orthogonal regions, history states, deferred events and terminate states. NovaInfra adds `StateMachineRuntime`: events go into a bounded FIFO queue first and are then processed one at a time by an external executor. The Runtime does not own the state machine object passed to it; the caller must make sure the state machine outlives the Runtime.

The state machine itself creates no threads. In single-threaded code, call `process_event()` directly; across threads or with asynchronous I/O, use `StateMachineRuntime::post()`.

## Module architecture

```mermaid
flowchart LR
    Event[Typed event]
    Runtime[StateMachineRuntime]
    Queue[Bounded FIFO queue]
    Executor[External executor]
    Drain[Single drain task]
    Machine[Boost.SML StateMachine]
    Callbacks[guard / action / entry / exit]
    Observe[ProcessReport / error callbacks]

    Event --> Runtime --> Queue
    Queue --> Drain
    Runtime -.optional scheduling.-> Executor --> Drain
    Drain --> Machine --> Callbacks
    Machine --> Observe
```

### Component responsibilities and data flow

`StateMachine<Definition, Policies...>` is the common alias for a Boost.SML state machine. Definition
returns a compile-time transition table. Events, states, guards and actions are all expressed as C++
types, and dependencies are injected when the state machine is constructed. The state machine only
tracks the current state and runs transitions; it owns no thread or async queue.

`StateMachineRuntime` does not own the Machine; it keeps only a reference to it and the event tasks.
`post()` moves the event value into a type-erased task and puts it in the bounded FIFO. With an executor
configured, only one drain task is submitted at a time, and it calls `process_event()` serially, so one
state machine never processes events concurrently. A drain task processes at most `maxDrainBatch`
(default 64) events in a row and then hands the queue to a new executor task to give up the worker; if
the executor rejects the handoff, the current task keeps draining. Without an executor, `poll()` runs
the same drain logic on the calling thread (not limited by `maxDrainBatch`; use `poll(maxEvents)` to
bound it).

### Concurrency, lifecycle and failure handling

The Runtime's lifecycle states are `RUNNING`, `STOPPING`, `STOPPED` and `FAILED`. When the queue is full
the policy can be BLOCK (wait at most `blockTimeout` and return `TIMEOUT` when it expires), REJECT (the
default) or DROP_NEWEST. When the executor rejects a drain task, the event of that `post()` is not
accepted and `EXECUTOR_REJECTED` is returned, while the Runtime stays RUNNING; events accepted earlier
stay queued and are rescheduled by the next `post()`, `waitIdle()` or `shutdown(DRAIN)`.
`shutdown(DRAIN)` processes accepted events, `shutdown(DISCARD)` clears events that have not started, and
`waitIdle()` waits for the queue and the drain task to finish. `shutdown()` itself does not wait for
events that are running.

The destructor discards pending events and returns only after a running drain has finished; executor closures that have not started yet and run later do not touch the Machine either. Destroying the Runtime from one of its own event callbacks or observer callbacks calls `std::terminate()`. Without an executor, keep calling `poll()` after DRAIN; the state stays STOPPING while events remain in the queue. Events may be move-only types, and payloads are destroyed outside the lock when the queue is cleared.

When a guard, action, entry or exit callback throws, the Runtime calls `onError`, clears the rest of the
queue and enters FAILED. Unmatched events can be observed through `onUnhandledEvent`, and processing
results through `onProcessed`. Callback exceptions are caught inside the Runtime and do not propagate to
the executor.

### Dependency boundaries

StateMachine depends on `NovaInfra::Core` and the vendored Boost.SML; the caller injects all thread
scheduling for the Runtime. It can be connected to `NovaInfra::ThreadPool` or another executor, but does
not depend on them directly and creates no workers of its own.

## Quick start

States and events are types, and event data lives directly in the event object instead of `std::any`:

```cpp
#include <novainfra/state_machine/state_machine.h>
#include <cassert>
#include <string>

struct Disconnected {};
struct Connecting {};
struct Connected {};
struct Connect {};
struct ConnectedReply { std::string peer; };

struct ConnectionMachine {
    auto operator()() const {
        using namespace novainfra::statemachine;
        const auto valid = [](const ConnectedReply& reply) {
            return !reply.peer.empty();
        };
        return make_transition_table(
            *state<Disconnected> + event<Connect> = state<Connecting>,
            state<Connecting> + event<ConnectedReply>[valid] = state<Connected>);
    }
};

novainfra::statemachine::StateMachine<ConnectionMachine> machine;
machine.process_event(Connect{});
machine.process_event(ConnectedReply{"sensor-01"});
assert(machine.is(novainfra::statemachine::state<Connected>));
```

Actions and guards can receive business objects through dependency injection:

```cpp
struct Metrics { void connected() {} };

struct Definition {
    auto operator()() const {
        using namespace novainfra::statemachine;
        return make_transition_table(
            *state<Disconnected> + event<Connect> / [](Metrics& metrics) {
                metrics.connected();
            } = state<Connecting>);
    }
};

Metrics metrics;
novainfra::statemachine::StateMachine<Definition> machine{metrics};
```

`process_event()` returns `true` if the current state chart handled the event and `false` if no transition matched. The state machine enters its initial state on construction; the initial state is marked with `*state<T>` in the transition table.

## Asynchronous runtime

Several threads can post events to the Runtime safely, but only one drain task runs for a state machine at any time:

```cpp
#include <novainfra/state_machine/runtime.h>

novainfra::statemachine::RuntimeOptions options;
options.capacity = 256;
options.queueFullPolicy = novainfra::statemachine::QueueFullPolicy::REJECT;
options.executor = [&pool](novainfra::statemachine::EventTask task) {
    return pool.tryPost(std::move(task));
};

novainfra::statemachine::StateMachineRuntime runtime(machine, options);
runtime.post(Connect{});
runtime.post(ConnectedReply{"sensor-01"});
runtime.shutdown(novainfra::statemachine::ShutdownMode::DRAIN);
runtime.waitIdle();
```

`shutdown(DRAIN)` stops accepting new events and keeps the accepted ones. It does not wait for the
external executor to finish, so the application should call `waitIdle()` afterwards to wait for the
queue to drain. `waitIdle()` returns `false` if events remain in the queue but the executor rejected the
resubmitted drain task; in that case `shutdown(DRAIN)` drops those events and counts them as dropped. Without an executor, `shutdown(DRAIN)` likewise only changes the lifecycle state, and the caller must keep calling
`poll()` to process the queue. With an external executor, the executor must live through the whole of `shutdown(DRAIN)` and `waitIdle()`.

Without a thread pool you can leave the executor unset and drive the queue with `poll()`. `poll()` without arguments processes events until the queue is momentarily empty, and `poll(maxEvents)` caps the number of events handled in one call. Several threads can call `poll()` safely; the Runtime drives the state machine serially. If producers keep posting events, use the bounded `poll(maxEvents)` so that a single call does not take a long time to return.

`post()` returns `ACCEPTED`, `QUEUE_FULL`, `DROPPED`, `STOPPED`, `TIMEOUT` or `EXECUTOR_REJECTED`; only `ACCEPTED` means the event was accepted. The queue-full policies are `BLOCK`, `REJECT` and `DROP_NEWEST`. Calling `post()` again from a state machine callback only queues the event, which runs after the current event has been processed.

The Runtime catches exceptions thrown by guard/action/entry/exit callbacks while an event is processed, calls `onError`, clears the remaining events and enters `FAILED`; the exception does not leak into the thread pool worker. The initial state's entry runs when the state machine is constructed, and exceptions during construction are the caller's to handle. Use `onUnhandledEvent` to record unmatched events and `onProcessed` to collect processing results and metrics.

## Advanced state charts

Boost.SML hierarchical states, orthogonal regions, history states, `process<>`, `defer<>`, the `X` terminate state and the `thread_safe<>` policy are all available through `novainfra::statemachine`. Organize complex state charts with hierarchical states and orthogonal regions rather than packing several interdependent flows into one large flat enum.

## Build and test

```bash
cmake --preset linux-ninja-debug
cmake --build --preset build-linux-ninja-debug -j2
ctest --test-dir build/linux-ninja-debug -R 'StateMachine' --output-on-failure
build/linux-ninja-debug/modules/state_machine/example_state_machine
```
