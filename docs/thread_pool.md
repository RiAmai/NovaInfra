# NovaInfra ThreadPool Module

**English** | [简体中文](thread_pool.zh-CN.md)

`NovaInfra::ThreadPool` is a thread pool for C++17 applications with a fixed number of workers and a bounded task queue.

## Module architecture

```mermaid
flowchart LR
    Caller[Caller]
    API[submit / post / trySubmit / tryPost]
    Task[Type-erased Task]
    Queue[Bounded wait queue]
    Workers[Fixed worker set]
    Future[std::future]
    Errors[Task exceptions / worker failures]
    State[accepting / healthy / shutdown]

    Caller --> API --> Task --> Queue --> Workers
    API --> Future
    Workers --> Future
    Workers --> Errors
    Errors --> State
    Caller --> State
```

### Component responsibilities and data flow

- `ThreadPool` creates a fixed number of workers and a bounded wait queue from `ThreadPoolOptions`.
- `submit()` wraps the callable in a `packaged_task` and returns a `future` that holds the result or the exception; `post()` is for fire-and-forget tasks.
- `trySubmit()`/`tryPost()` return immediately when the queue is full or the pool has stopped accepting tasks; the blocking versions wait for queue space.
- A worker takes a type-erased Task from the queue, runs it, updates the active/idle statistics and keeps consuming; the queue capacity does not include running tasks.
- As with `std::thread`/`std::async`, the callable and its arguments are copied by value (rvalues moved) into the task and invoked as rvalues on the worker; once the submit call returns, the task no longer refers to any of the caller's objects. Use `std::ref`/`std::cref` explicitly when you need reference semantics.

### Concurrency, lifecycle and failure handling

The queue, the accepting state, the active task count and the failure information are protected by a
mutex, condition variables and state fields. An exception from a user task on a worker affects only that
task: `submit()` rethrows it through the future, and `post()` hands it to `onUnhandledException`. An
internal worker failure puts the pool into the unhealthy state and stops it accepting new tasks; tasks
that have started keep running, and the remaining workers try to drain the queue.

`shutdown()` first stops accepting new tasks, then waits for accepted tasks to finish and joins all
workers; the destructor has the same drain semantics. `waitIdle()` waits only for the tasks accepted at
the time of the call. A worker must not call a blocking submit, `waitIdle()` or `shutdown()`; doing so
triggers the deadlock guard or terminates the process.

### Dependency boundaries

ThreadPool depends on `NovaInfra::Core` and the C++ threads library, not on EventBus, StateMachine or
Logger. Modules that inject a ThreadPool through `tryPost` must handle the queue-full and pool-closed
return values themselves.

## Quick start

```cpp
#include <novainfra/thread_pool/thread_pool.h>
#include <cassert>

novainfra::threadpool::ThreadPoolOptions options;
options.workerCount = 4;
options.queueCapacity = 1024;
novainfra::threadpool::ThreadPool pool(options);

auto result = pool.submit([](int value) { return value * 2; }, 21);
pool.post([] { /* background work */ });
assert(result.get() == 42);
```

When the bounded queue is full, `submit` and `post` apply backpressure and wait for a free slot.
`queueCapacity` limits only tasks waiting in the queue, not tasks a worker is running.
The `trySubmit` and `tryPost` versions never block; when the queue has no space they return `std::nullopt` and `false` respectively.
Submitting after the pool has shut down throws `std::runtime_error`; the non-blocking versions report the failure through their return value.

Task arguments follow `std::thread`/`std::async`: the callable and its arguments are copied by value
into the task (rvalues are moved) and invoked as rvalues on the worker. The caller's local variables can
therefore be destroyed as soon as the submit call returns; for example, the common executor adapter
`[&pool](std::function<void()> task) { return pool.tryPost(task); }` is safe.

To modify a caller's object from a task, pass `std::ref(x)` or `std::cref(x)` explicitly; the caller must
keep the object alive until the task finishes and make concurrent access safe. If the callable takes a
non-const reference and the caller passes a plain lvalue, compilation fails with an explanatory message,
so a task cannot silently modify a copy:

```cpp
int counter = 0;
pool.submit([](int value) { return value + 1; }, counter);  // copies counter
pool.submit([](int &value) { ++value; }, std::ref(counter)).get(); // explicit reference
// pool.submit([](int &value) { ++value; }, counter);       // compile error: needs std::ref
```

Move-only arguments (such as `std::unique_ptr`) must be passed as rvalues.

`submit` stores a task exception in the returned `std::future`, and the caller rethrows it with `get()`.
Exceptions from `post` are passed to `ThreadPoolOptions::onUnhandledException`; without a handler, the
pool writes a diagnostic to `stderr`, and the worker keeps running later tasks.

The destructor performs a drain shutdown. Calling `shutdown()` explicitly has the same effect: new tasks
are rejected and all accepted tasks run to completion. Repeated calls are safe (idempotent).
`shutdown()` must not be called from a worker task of the same pool; the current implementation prints a diagnostic and calls `std::terminate()`.

`waitIdle()` waits until the task queue is empty and no task is running; when it returns, the callables
and arguments held by finished tasks (including lambda captures) have been destroyed. It covers only the
tasks accepted when the wait started; if other producers keep submitting, new tasks may exist after
`waitIdle()` returns. To drain completely, stop the producers first and then call `shutdown()`. Calling
`waitIdle()` from a worker task of the pool itself could deadlock, so such a call throws
`std::logic_error`.

A pool worker must not call the blocking `post` or `submit` while the queue is full, or all workers could
end up waiting for each other; such a call throws `std::logic_error` immediately. Inside a worker, prefer
`tryPost` or `trySubmit` and handle the queue-full return value. When the queue has space, submissions
from a worker are queued normally. The pool is not a fork-join or work-stealing executor: even when
submission succeeds, workers waiting on futures from the same pool can still deadlock at the task level.

If an internal error that is not a user task exception occurs on a worker, the pool enters the failed
state and stops accepting new tasks. Query the failure with `healthy()` and `failure()`, or receive a
notification through `ThreadPoolOptions::onWorkerFailure`. Tasks that have started keep running, and
queued tasks are handed to the remaining workers to drain. If every worker fails, `submit` tasks that
have not started end with `broken_promise`. The failure callback runs on a worker; keep it short and
non-blocking, and do not wait for tasks of the same pool or call `shutdown()` from it.

A `workerCount` of zero uses `std::thread::hardware_concurrency()` and creates at least one worker. For
CPU-bound tasks, a worker count close to the number of logical CPUs is usually appropriate; I/O-bound
tasks can use more, and the exact number should come from load tests that account for task blocking time
and system load. On machines with many cores the default may create a lot of threads, so set the count
explicitly in production.

## Build and test

```bash
cmake --preset linux-ninja-debug
cmake --build --preset build-linux-ninja-debug -j2
ctest --test-dir build/linux-ninja-debug -R '^ThreadPool' --output-on-failure
```

Build the benchmarks with `-DNOVAINFRA_THREAD_POOL_BUILD_BENCHMARKS=ON`. They cover `post`, `submit`,
single and multiple producers, small and large queues, and large lambda captures; the output is a
baseline for comparison on the current machine, not a measure of business workload performance.

## Production capacity and latency

Choose the worker count from the CPU quota, task duration and blocking ratio first, then choose the capacity from the acceptable queueing time. A larger capacity keeps more tasks and their captured objects in the queue and can raise tail latency; throughput numbers for empty tasks do not represent business workloads. The benchmarks also measure the enqueue-to-completion P50/P95/P99 of CPU-bound tasks for different combinations of worker count and queue capacity (including the time producers wait for queue space), and report the peak process RSS.
