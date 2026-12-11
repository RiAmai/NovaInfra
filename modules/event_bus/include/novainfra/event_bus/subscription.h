#pragma once

#include <novainfra/event_bus/export.h>
#include <novainfra/core/macros.h>
#include <novainfra/core/namespace.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>

NOVAINFRA_NAMESPACE_BEGIN
namespace eventbus {
namespace detail {
struct Slot {
    explicit Slot(std::uint64_t value, std::function<void(const void *)> function)
        : id(value), callback(std::move(function))
    {
    }
    std::uint64_t id;
    std::function<void(const void *)> callback;
    std::atomic<bool> active{true};
    // Callbacks currently running for this slot, and cancel() calls waiting for them.
    std::atomic<std::uint32_t> inFlight{0};
    std::atomic<std::uint32_t> waiters{0};
    std::mutex mutex;
    std::condition_variable drained;
};

// Deactivate the slot and wait for running callbacks (see Subscription::cancel()).
NOVAINFRA_EVENT_BUS_API void cancelSlot(Slot &slot) NOVAINFRA_NOEXCEPT;
}  // namespace detail

/**
 * @brief EventBus 订阅句柄。
 *
 * 句柄采用 RAII 语义，析构时自动取消订阅。对象不可复制但可以移动。
 */
class NOVAINFRA_EVENT_BUS_API Subscription
{
public:
    /** @brief 创建空订阅句柄。 */
    Subscription() = default;
    /** @brief 从内部订阅槽创建句柄。 @param slot 内部订阅槽。 */
    explicit Subscription(std::shared_ptr<detail::Slot> slot) : slot_(std::move(slot)) {}
    /** @brief 析构并自动取消订阅。 */
    ~Subscription() { cancel(); }

    Subscription(const Subscription &) = delete;
    Subscription &operator=(const Subscription &) = delete;
    /** @brief 移动构造订阅句柄。 @param other 要转移的句柄。 */
    Subscription(Subscription &&other) NOVAINFRA_NOEXCEPT : slot_(std::move(other.slot_)) {}
    /**
     * @brief 移动赋值订阅句柄。
     * @param other 要转移的句柄；赋值前当前订阅会被取消。
     * @return 当前句柄。
     */
    Subscription &operator=(Subscription &&other) NOVAINFRA_NOEXCEPT
    {
        if (this != &other) {
            cancel();
            slot_ = std::move(other.slot_);
        }
        return *this;
    }

    /**
     * @brief 取消订阅；重复调用是安全的。
     *
     * 返回后不会再有新的回调开始，并且等待该订阅正在其他线程执行的回调全部结束，
     * 因此回调捕获的对象（例如 this）可以在 cancel() 返回后安全销毁。
     * 在该订阅自己的回调中调用时不等待（否则会等待自己），立即返回。
     * @warning 不要在持有某个锁时调用 cancel()，如果该订阅的回调也需要这个锁，会死锁。
     */
    void cancel() NOVAINFRA_NOEXCEPT
    {
        if (slot_) {
            detail::cancelSlot(*slot_);
            slot_.reset();
        }
    }
    /** @brief 返回订阅当前是否仍有效。 */
    bool active() const NOVAINFRA_NOEXCEPT { return slot_ && slot_->active.load(std::memory_order_acquire); }
    /** @brief 返回订阅唯一 ID；无效句柄返回 0。 */
    std::uint64_t id() const NOVAINFRA_NOEXCEPT { return slot_ ? slot_->id : 0; }

private:
    std::shared_ptr<detail::Slot> slot_;
};

}  // namespace eventbus
NOVAINFRA_NAMESPACE_END
