#pragma once

#include <novainfra/logger/types.h>

#include <novainfra/logger/export.h>
#include <novainfra/core/namespace.h>

#include <atomic>

NOVAINFRA_NAMESPACE_BEGIN
namespace log::detail {

using LevelType = std::atomic<Level>;

/**
 * Lower bound of the levels the current default logger accepts: its level, or
 * Trace while it records a backtrace; Off after the Registry was destroyed.
 * The default-logger macros and free functions test it before touching the
 * Registry, so filtered calls cost one relaxed load. Maintained by Registry and
 * Logger; never written by user code.
 */
extern NOVAINFRA_LOGGER_API LevelType defaultLevelGate;

inline bool defaultLoggerMayLog(Level level) NOVAINFRA_NOEXCEPT
{
    return level != Level::Off && level >= defaultLevelGate.load(std::memory_order_relaxed);
}

}  // namespace log::detail
NOVAINFRA_NAMESPACE_END
