#pragma once

#include <novainfra/core/namespace.h>

#include <string>
#include <vector>

NOVAINFRA_NAMESPACE_BEGIN
namespace config {
namespace detail {

// Returns a point-in-time copy of the "NAME=value" entries of the process
// environment whose name starts with prefix; nothing if prefix is empty.
// Reads environ, so it must not run concurrently with setenv()/putenv();
// ConfigManager calls it only on the thread that calls load() or reload().
std::vector<std::string> currentEnvironment(const std::string &prefix);

}  // namespace detail
}  // namespace config
NOVAINFRA_NAMESPACE_END
