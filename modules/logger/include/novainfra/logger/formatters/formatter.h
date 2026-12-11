#pragma once

#include <novainfra/logger/types.h>
#include <novainfra/logger/detail/log_msg.h>

#include <novainfra/logger/export.h>
#include <novainfra/core/namespace.h>

#include <memory>
#include <string>

NOVAINFRA_NAMESPACE_BEGIN
namespace log::formatters {

class NOVAINFRA_LOGGER_API IFormatter
{
public:
    virtual ~IFormatter() = default;
    virtual void format(const detail::LogMsg &msg, std::string &dst) = 0;
    virtual std::unique_ptr<IFormatter> clone() const = 0;
};

}  // namespace log::formatters
NOVAINFRA_NAMESPACE_END
