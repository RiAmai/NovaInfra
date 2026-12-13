#pragma once

// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2016-present Gabi Melman and spdlog contributors
// SPDX-FileCopyrightText: 2026 Ariyali_
//
// Portions derived from spdlog.
// Distributed under the MIT License; see THIRD_PARTY_NOTICES.md.

#include <novainfra/core/namespace.h>
#include <novainfra/core/macros.h>

#include <cassert>
#include <vector>
#include <limits>
#include <stdexcept>

// Circular queue view of std::vector.
//
// Thread Safety:
// - This class is NOT thread-safe by design for performance reasons.
// - If used in a multi-threaded context, external synchronization is required.
// - All operations (push_back, pop_front, empty, full, etc.) must be protected
//   by a mutex or other synchronization mechanism when accessed from multiple threads.
//
// Example with mutex:
//   std::mutex mtx;
//   CircularQueue<int> queue(100);
//
//   // Thread 1: Push
//   {
//       std::lock_guard<std::mutex> lock(mtx);
//       queue.push_back(42);
//   }
//
//   // Thread 2: Pop
//   {
//       std::lock_guard<std::mutex> lock(mtx);
//       if (!queue.empty()) {
//           int value = queue.front();
//           queue.pop_front();
//       }
//   }
NOVAINFRA_NAMESPACE_BEGIN

template <typename T>
class CircularQueue
{
    static size_t storageSize(size_t capacity)
    {
        if (capacity == std::numeric_limits<size_t>::max()) {
            NOVAINFRA_THROW(std::length_error("CircularQueue capacity overflows storage size"));
        }
        return capacity + 1;
    }
    size_t maxItems_ = 0;
    typename std::vector<T>::size_type head_ = 0;
    typename std::vector<T>::size_type tail_ = 0;
    size_t overrunCnt_ = 0;
    std::vector<T> v_;

public:
    using ValueType = T;

    // empty ctor - create a disabled queue with no elements allocated at all
    CircularQueue() = default;

    explicit CircularQueue(size_t maxItems)
        : maxItems_(storageSize(maxItems)),  // one item is reserved as marker for full queue
          v_(maxItems_)
    {
    }
    CircularQueue(const CircularQueue &other) = default;
    CircularQueue &operator=(const CircularQueue &other) = default;

    // move cannot be default,
    // since we need to reset head_, tail_, etc to zero in the moved object
    CircularQueue(CircularQueue &&other) NOVAINFRA_NOEXCEPT { copyMoveable(std::move(other)); }
    CircularQueue &operator=(CircularQueue &&other) NOVAINFRA_NOEXCEPT
    {
        if (this == &other) {
            return *this;
        }
        copyMoveable(std::move(other));
        return *this;
    }

    // push back, overrun (oldest) item if no room left
    void pushBack(T &&item)
    {
        if (maxItems_ > 0) {
            v_[tail_] = std::move(item);
            tail_ = (tail_ + 1) % maxItems_;

            if (tail_ == head_)  // overrun last item if full
            {
                v_[head_] = T{};
                head_ = (head_ + 1) % maxItems_;
                ++overrunCnt_;
            }
        }
    }

    // Return reference to the front item.
    // If there are no elements in the container, the behavior is undefined.
    const T &front() const { return v_[head_]; }

    T &front() { return v_[head_]; }

    // Return number of elements actually stored
    size_t size() const
    {
        if (tail_ >= head_) {
            return tail_ - head_;
        } else {
            return maxItems_ - (head_ - tail_);
        }
    }

    // Return const reference to item by index.
    // If index is out of range 0…size()-1, the behavior is undefined.
    const T &at(size_t i) const
    {
        assert(i < size());
        return v_[(head_ + i) % maxItems_];
    }

    // Pop item from front.
    // If there are no elements in the container, the behavior is undefined.
    void popFront()
    {
        v_[head_] = T{};
        head_ = (head_ + 1) % maxItems_;
    }

    bool empty() const { return tail_ == head_; }

    bool full() const
    {
        // head is ahead of the tail by 1
        if (maxItems_ > 0) {
            return ((tail_ + 1) % maxItems_) == head_;
        }
        return false;
    }

    size_t overrunCounter() const { return overrunCnt_; }

    void resetOverrunCounter() { overrunCnt_ = 0; }

private:
    // copy from other&& and reset it to disabled state
    void copyMoveable(CircularQueue &&other) NOVAINFRA_NOEXCEPT
    {
        maxItems_ = other.maxItems_;
        head_ = other.head_;
        tail_ = other.tail_;
        overrunCnt_ = other.overrunCnt_;
        v_ = std::move(other.v_);

        // put &&other in disabled, but valid state
        other.maxItems_ = 0;
        other.head_ = other.tail_ = 0;
        other.overrunCnt_ = 0;
    }
};

NOVAINFRA_NAMESPACE_END  // namespace novainfra
