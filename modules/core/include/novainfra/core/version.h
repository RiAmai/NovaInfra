#pragma once

#include "namespace.h"

NOVAINFRA_NAMESPACE_BEGIN
namespace core {
constexpr int kMajor = NOVAINFRA_VERSION_MAJOR;
constexpr int kMinor = NOVAINFRA_VERSION_MINOR;
constexpr int kPatch = NOVAINFRA_VERSION_PATCH;

inline int majorVersion()
{
    return kMajor;
}
inline int minorVersion()
{
    return kMinor;
}
inline int patchVersion()
{
    return kPatch;
}
}  // namespace core
NOVAINFRA_NAMESPACE_END  // namespace novainfra
