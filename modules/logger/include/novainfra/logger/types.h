#pragma once

#include <novainfra/core/macros.h>
#include <novainfra/core/types.h>

#include <fmt/format.h>

#include <functional>
#include <string>
#include <string_view>

#define NOVAINFRA_LOG_LEVEL_TRACE    0
#define NOVAINFRA_LOG_LEVEL_DEBUG    1
#define NOVAINFRA_LOG_LEVEL_INFO     2
#define NOVAINFRA_LOG_LEVEL_WARN     3
#define NOVAINFRA_LOG_LEVEL_ERROR    4
#define NOVAINFRA_LOG_LEVEL_CRITICAL 5
#define NOVAINFRA_LOG_LEVEL_OFF      6

NOVAINFRA_NAMESPACE_BEGIN
namespace log {

using ErrHandler = std::function<void(const std::string &errMsg)>;

/**
 * @brief Log severity.
 *
 * The enumerators are PascalCase so they cannot collide with the DEBUG / ERROR
 * object-like macros that build systems and platform headers commonly define.
 */
enum class Level : int {
    Trace = NOVAINFRA_LOG_LEVEL_TRACE,
    Debug = NOVAINFRA_LOG_LEVEL_DEBUG,
    Info = NOVAINFRA_LOG_LEVEL_INFO,
    Warn = NOVAINFRA_LOG_LEVEL_WARN,
    Error = NOVAINFRA_LOG_LEVEL_ERROR,
    Critical = NOVAINFRA_LOG_LEVEL_CRITICAL,
    Off = NOVAINFRA_LOG_LEVEL_OFF,

    // Deprecated 0.1 spellings, removed in a future release. Each one is only
    // declared when no macro of the same name is visible.
#ifndef NOVAINFRA_LOG_NO_DEPRECATED_LEVELS
#  ifndef TRACE
    TRACE [[deprecated("use Level::Trace")]] = Trace,
#  endif
#  ifndef DEBUG
    DEBUG [[deprecated("use Level::Debug")]] = Debug,
#  endif
#  ifndef INFO
    INFO [[deprecated("use Level::Info")]] = Info,
#  endif
#  ifndef WARN
    WARN [[deprecated("use Level::Warn")]] = Warn,
#  endif
#  ifndef ERROR
    ERROR [[deprecated("use Level::Error")]] = Error,
#  endif
#  ifndef CRITICAL
    CRITICAL [[deprecated("use Level::Critical")]] = Critical,
#  endif
#  ifndef OFF
    OFF [[deprecated("use Level::Off")]] = Off,
#  endif
#endif
};

struct SourceLocation {
    NOVAINFRA_CONSTEXPR SourceLocation() = default;
    NOVAINFRA_CONSTEXPR SourceLocation(std::string_view filenameIn, int lineIn, std::string_view funcnameIn)
        : file{filenameIn}, line{lineIn}, function{funcnameIn}
    {
    }

    static NOVAINFRA_CONSTEXPR SourceLocation fromStatic(std::string_view filenameIn, int lineIn,
                                                         std::string_view funcnameIn)
    {
        return SourceLocation(filenameIn, lineIn, funcnameIn, true);
    }

    NOVAINFRA_CONSTEXPR bool empty() const NOVAINFRA_NOEXCEPT { return line <= 0; }
    NOVAINFRA_CONSTEXPR bool hasStaticStorage() const NOVAINFRA_NOEXCEPT { return hasStaticStorage_; }

    std::string_view file;
    int line = 0;
    std::string_view function;

private:
    NOVAINFRA_CONSTEXPR SourceLocation(std::string_view filenameIn, int lineIn, std::string_view funcnameIn,
                                       bool hasStaticStorage)
        : file{filenameIn}, line{lineIn}, function{funcnameIn}, hasStaticStorage_{hasStaticStorage}
    {
    }

    bool hasStaticStorage_{false};
};

template <typename Char>
#if FMT_VERSION >= 90101
using FmtRuntimeString = fmt::runtime_format_string<Char>;
#else
using FmtRuntimeString = fmt::basic_runtime<Char>;
#endif

}  // namespace log
NOVAINFRA_NAMESPACE_END
