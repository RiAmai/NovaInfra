#pragma once

// Internal: maintenance of log::detail::defaultLevelGate (see level_storage.h).

#include <novainfra/logger/logger.h>

NOVAINFRA_NAMESPACE_BEGIN
namespace log::detail {

// Recompute the gate if `logger` is the current default logger. Called after
// any change to a logger's level or backtrace state. Never calls into Registry
// (Registry's constructor configures its first logger before it is published).
void refreshDefaultLevelGate(const Logger &logger) NOVAINFRA_NOEXCEPT;

// Called by Registry whenever the default logger changes. nullptr closes the
// gate (Registry destroyed).
void publishDefaultLogger(const Logger *logger) NOVAINFRA_NOEXCEPT;

}  // namespace log::detail
NOVAINFRA_NAMESPACE_END
