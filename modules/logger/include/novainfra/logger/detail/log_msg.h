#pragma once

#include <novainfra/logger/export.h>

#include <novainfra/logger/types.h>

#include <novainfra/core/os_utils.h>
#include <novainfra/core/namespace.h>


NOVAINFRA_NAMESPACE_BEGIN
namespace log::detail {

struct NOVAINFRA_LOGGER_API LogMsg {
    LogMsg() = default;
    LogMsg(SystemTimePoint logTime, SourceLocation loc, std::string_view loggerNameIn, Level levelIn,
           std::string_view msg)
        : timestamp(logTime), level(levelIn)
#ifndef NOVAINFRA_NO_THREAD_ID
          ,
          threadId(core::threadId())
#endif
          ,
          source(loc), loggerName(loggerNameIn), message(msg)
    {
    }
    LogMsg(SystemTimePoint logTime, Level levelIn, std::size_t threadIdIn, SourceLocation loc,
           std::string_view loggerNameIn, std::string_view msg)
        : timestamp(logTime), level(levelIn), threadId(threadIdIn), source(loc), loggerName(loggerNameIn),
          message(msg)
    {
    }
    LogMsg(SourceLocation loc, std::string_view loggerNameIn, Level levelIn, std::string_view msg)
        : LogMsg(core::now(), loc, loggerNameIn, levelIn, msg)
    {
    }
    LogMsg(std::string_view loggerNameIn, Level levelIn, std::string_view msg)
        : LogMsg(core::now(), SourceLocation{}, loggerNameIn, levelIn, msg)
    {
    }
    LogMsg(const LogMsg &other) = default;
    LogMsg &operator=(const LogMsg &other) = default;

    SystemTimePoint timestamp;
    Level level{Level::Off};
    std::size_t threadId{0};
    SourceLocation source;
    std::string_view loggerName;
    std::string_view message;
};

}  // namespace log::detail

namespace log {
using LogMsg = detail::LogMsg;
}
NOVAINFRA_NAMESPACE_END
