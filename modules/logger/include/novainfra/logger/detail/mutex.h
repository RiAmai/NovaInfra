#pragma once

#include <novainfra/logger/export.h>

#include <novainfra/core/namespace.h>

#include <mutex>
#include <type_traits>

NOVAINFRA_NAMESPACE_BEGIN
namespace log::detail {

struct NullMutex {
    void lock() const {}
    void unlock() const {}
};

struct NOVAINFRA_LOGGER_API ConsoleMutex {
    using Mutex = std::mutex;

    static Mutex &mutex()
    {
        // Intentionally leaked so static-duration loggers flushing during
        // process teardown never lock a destroyed mutex.
        static auto *sharedMutex = new Mutex();
        return *sharedMutex;
    }
};

struct NOVAINFRA_LOGGER_API ConsoleNullMutex {
    using Mutex = NullMutex;

    static Mutex &mutex()
    {
        static Mutex sharedMutex;
        return sharedMutex;
    }
};

template <typename MutexOrPolicy, typename = void>
struct ConsoleMutexTraits {
    using Mutex = MutexOrPolicy;

    static Mutex &mutex()
    {
        static Mutex sharedMutex;
        return sharedMutex;
    }
};

template <typename MutexPolicy>
struct ConsoleMutexTraits<MutexPolicy, std::void_t<typename MutexPolicy::Mutex>> {
    using Mutex = typename MutexPolicy::Mutex;

    static Mutex &mutex() { return MutexPolicy::mutex(); }
};

}  // namespace log::detail
NOVAINFRA_NAMESPACE_END
