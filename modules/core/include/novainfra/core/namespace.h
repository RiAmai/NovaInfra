#pragma once

#include <novainfra/core/build_config.h>

// All NovaInfra symbols live in NOVAINFRA_NAMESPACE (default: novainfra) inside
// an inline ABI namespace. The ABI tag encodes the version and every build
// option that changes header code or layout (see build_config.h), so objects
// compiled against differently configured NovaInfra builds fail to link instead
// of silently violating the ODR. Code keeps writing novainfra::log::Logger.

#ifndef NOVAINFRA_NAMESPACE
#  define NOVAINFRA_NAMESPACE novainfra
#endif

#ifndef NOVAINFRA_NAMESPACE_BEGIN
#  define NOVAINFRA_NAMESPACE_BEGIN                                                                \
      namespace NOVAINFRA_NAMESPACE {                                                              \
      inline namespace NOVAINFRA_ABI_TAG {
#endif

#ifndef NOVAINFRA_NAMESPACE_END
#  define NOVAINFRA_NAMESPACE_END                                                                  \
      }                                                                                            \
      }
#endif
