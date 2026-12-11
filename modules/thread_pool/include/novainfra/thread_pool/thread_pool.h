#pragma once

#include <novainfra/thread_pool/export.h>
#include <novainfra/core/macros.h>
#include <novainfra/core/namespace.h>
#include <novainfra/thread_pool/types.h>

#include <cstddef>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <tuple>
#include <type_traits>
#include <utility>

NOVAINFRA_NAMESPACE_BEGIN
namespace threadpool {

namespace detail {
/**
 * @brief Describes how a task built from (F, Args...) is stored and invoked.
 *
 * Tasks follow std::thread / std::async semantics: the callable and every
 * argument are decay-copied (or moved, for rvalues) into the task, and invoked
 * as rvalues on the worker. Nothing the caller passes is referenced after
 * submit()/post() returns, unless it is explicitly wrapped in std::ref/std::cref.
 */
template <typename F, typename... Args>
struct TaskTraits {
    using Function = std::decay_t<F>;
    static constexpr bool invocable = std::is_invocable_v<Function, std::decay_t<Args>...>;
    // Lazily selected so a non-invocable task reports the static_assert below
    // instead of a hard error in the declaration of submit().
    using Result = typename std::conditional_t<invocable, std::invoke_result<Function, std::decay_t<Args>...>,
                                               std::common_type<void>>::type;
};

template <typename F, typename... Args>
using task_result_t = typename TaskTraits<F, Args...>::Result;

template <typename F, typename... Args>
auto bindTask(F &&function, Args &&...args)
{
    static_assert(TaskTraits<F, Args...>::invocable,
                  "ThreadPool copies the callable and its arguments like std::thread and invokes them as "
                  "rvalues. Pass std::ref(x) / std::cref(x) for parameters taken by non-const reference, "
                  "and make sure the callable accepts the decayed (copied) argument types.");
    using Result = task_result_t<F, Args...>;
    // std::tuple<std::decay_t<Args>...> (not std::make_tuple) keeps
    // std::reference_wrapper intact; it converts to T& when invoked.
    return [function = std::decay_t<F>(std::forward<F>(function)),
            arguments = std::tuple<std::decay_t<Args>...>(std::forward<Args>(args)...)]() mutable -> Result {
        return std::apply(
            [&function](auto &...unpacked) -> Result {
                return std::invoke(std::move(function), std::move(unpacked)...);
            },
            arguments);
    };
}
}  // namespace detail

/**
 * @brief 固定 worker 数量和有界等待队列的线程池。
 *
 * submit/trySubmit 返回 future，post/tryPost 用于 fire-and-forget 任务。
 * 线程池析构时会 drain 已接受任务并等待 worker 退出。
 */
class NOVAINFRA_THREAD_POOL_API ThreadPool
{
private:
    // Type-erased task interface stored by the worker queue.
    struct Task {
        virtual ~Task() = default;
        virtual void run() = 0;
    };

    template <typename F>
    struct TaskModel NOVAINFRA_FINAL : Task {
        explicit TaskModel(F &&function) : function_(std::forward<F>(function)) {}
        // Execute the concrete callable held by this task.
        void run() NOVAINFRA_OVERRIDE { function_(); }
        F function_;
    };

    template <typename F>
    static std::unique_ptr<Task> makeTask(F &&function)
    {
        using Function = std::decay_t<F>;
        return std::unique_ptr<Task>(new TaskModel<Function>(std::forward<F>(function)));
    }

public:
    /**
     * @brief 创建线程池。
     * @param options worker 数量、队列容量和异常处理回调。
     */
    explicit ThreadPool(ThreadPoolOptions options = {});
    /** @brief drain 已接受任务并等待所有 worker 退出。 */
    ~ThreadPool() NOVAINFRA_NOEXCEPT;

    NOVAINFRA_DISABLE_COPY_MOVE(ThreadPool)

    /**
     * @brief 提交一个有返回值的任务并等待队列空间。
     * @tparam F 可调用对象类型。
     * @tparam Args 传给可调用对象的参数类型。
     * @param function 要在线程池中执行的函数。
     * @param args 传给函数的参数。与 std::thread 一样按值复制（右值移动）到任务中；需要引用语义时
     *             使用 std::ref / std::cref，并自行保证被引用对象在任务完成前有效。
     * @return 保存任务返回值或异常的 future。
     * @throws std::runtime_error 线程池已停止接受任务时抛出。
     * @throws std::logic_error worker 任务阻塞提交导致潜在死锁时抛出。
     */
    template <typename F, typename... Args>
    auto submit(F &&function, Args &&...args) -> std::future<detail::task_result_t<F, Args...>>
    {
        using Result = detail::task_result_t<F, Args...>;
        auto bound = detail::bindTask(std::forward<F>(function), std::forward<Args>(args)...);
        std::packaged_task<Result()> packaged(std::move(bound));
        auto result = packaged.get_future();
        enqueue(makeTask([task = std::move(packaged)]() mutable { task(); }), true);
        return result;
    }

    /**
     * @brief 提交一个无返回值任务并等待队列空间。
     * @tparam F 可调用对象类型。
     * @tparam Args 传给可调用对象的参数类型。
     * @param function 要在线程池中执行的函数。
     * @param args 传给函数的参数，按值复制（右值移动）到任务中；引用语义需使用 std::ref / std::cref。
     * @throws std::runtime_error 线程池已停止接受任务时抛出。
     * @throws std::logic_error worker 任务阻塞提交导致潜在死锁时抛出。
     */
    template <typename F, typename... Args>
    void post(F &&function, Args &&...args)
    {
        auto bound = detail::bindTask(std::forward<F>(function), std::forward<Args>(args)...);
        enqueue(makeTask([this, task = std::move(bound)]() mutable {
                    NOVAINFRA_TRY
                    {
                        task();
                    }
                    NOVAINFRA_CATCH_ALL_BODY({ handleUnhandledException(std::current_exception()); })
                }),
                true);
    }

    /**
     * @brief 非阻塞提交一个有返回值的任务。
     * @tparam F 可调用对象类型。
     * @tparam Args 传给可调用对象的参数类型。
     * @param function 要在线程池中执行的函数。
     * @param args 传给函数的参数，按值复制（右值移动）到任务中。
     * @return 成功时包含 future；队列已满或线程池已停止时返回空值。
     */
    template <typename F, typename... Args>
    auto trySubmit(F &&function,
                   Args &&...args) -> std::optional<std::future<detail::task_result_t<F, Args...>>>
    {
        using Result = detail::task_result_t<F, Args...>;
        auto bound = detail::bindTask(std::forward<F>(function), std::forward<Args>(args)...);
        std::packaged_task<Result()> packaged(std::move(bound));
        auto result = packaged.get_future();
        if (!enqueue(makeTask([task = std::move(packaged)]() mutable { task(); }), false)) {
            return std::nullopt;
        }
        return std::optional<std::future<Result>>(std::move(result));
    }

    /**
     * @brief 非阻塞提交一个无返回值任务。
     * @tparam F 可调用对象类型。
     * @tparam Args 传给可调用对象的参数类型。
     * @param function 要在线程池中执行的函数。
     * @param args 传给函数的参数，按值复制（右值移动）到任务中。
     * @return 成功入队返回 true；队列已满或线程池已停止返回 false。
     */
    template <typename F, typename... Args>
    bool tryPost(F &&function, Args &&...args)
    {
        auto bound = detail::bindTask(std::forward<F>(function), std::forward<Args>(args)...);
        return enqueue(makeTask([this, task = std::move(bound)]() mutable {
                           NOVAINFRA_TRY
                           {
                               task();
                           }
                           NOVAINFRA_CATCH_ALL_BODY({ handleUnhandledException(std::current_exception()); })
                       }),
                       false);
    }

    /**
     * @brief 等待当前队列和正在执行的任务都为空。
     * @note 返回时，已完成任务持有的可调用对象和参数（包括 lambda 捕获）都已析构。
     * @note 其他线程随后提交的新任务不包含在本次等待范围内。
     * @throws std::logic_error 在线程池自己的 worker 中调用时抛出。
     */
    void waitIdle();
    /**
     * @brief 停止接受任务，执行已接受任务并等待所有 worker 退出。
     * @note 重复调用是安全的；不能从本线程池的 worker 中调用。
     */
    void shutdown() NOVAINFRA_NOEXCEPT;

    /** @brief 返回当前是否接受新任务。 */
    bool accepting() const NOVAINFRA_NOEXCEPT;
    /** @brief 返回是否尚未记录 worker 内部故障。 */
    bool healthy() const NOVAINFRA_NOEXCEPT;
    /** @brief 返回首次记录的 worker 内部故障；没有故障时返回空异常指针。 */
    std::exception_ptr failure() const NOVAINFRA_NOEXCEPT;
    /** @brief 返回配置的 worker 数量。 */
    std::size_t workerCount() const NOVAINFRA_NOEXCEPT;
    /** @brief 返回当前等待队列中的任务数量。 */
    std::size_t queueSize() const NOVAINFRA_NOEXCEPT;
    /** @brief 返回当前正在执行的任务数量。 */
    std::size_t activeTaskCount() const NOVAINFRA_NOEXCEPT;
    /** @brief 返回线程池当前状态快照。 */
    ThreadPoolStats stats() const NOVAINFRA_NOEXCEPT;

private:
    // Enqueue a task, optionally applying bounded-queue backpressure.
    bool enqueue(std::unique_ptr<Task> task, bool block);
    // Dispatch a fire-and-forget task exception to the configured handler.
    void handleUnhandledException(std::exception_ptr exception) NOVAINFRA_NOEXCEPT;
    // Decrement active task count and wake idle waiters when the pool becomes idle.
    void taskFinished() NOVAINFRA_NOEXCEPT;
    // Worker main loop: dequeue, execute, classify failures, and exit cleanly.
    void workerLoop() NOVAINFRA_NOEXCEPT;
    // Record the first internal worker failure and stop accepting tasks.
    void recordWorkerFailure(std::exception_ptr exception) NOVAINFRA_NOEXCEPT;
    // Account for a worker exit and abandon queued tasks after total worker loss.
    void workerExited() NOVAINFRA_NOEXCEPT;

    struct State;
    std::unique_ptr<State> state_;
#ifdef NOVAINFRA_THREAD_POOL_TESTING
    friend class ThreadPoolTestAccess;
#endif
    static thread_local ThreadPool *currentWorkerPool_;
};

}  // namespace threadpool
NOVAINFRA_NAMESPACE_END
