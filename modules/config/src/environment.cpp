#include "environment.h"

#include <cstring>
#include <unistd.h>

NOVAINFRA_NAMESPACE_BEGIN
namespace config {
namespace detail {

std::vector<std::string> currentEnvironment(const std::string &prefix)
{
    std::vector<std::string> result;
    if (prefix.empty())
        return result;
    for (char *const *item = environ; item && *item; ++item)
        if (std::strncmp(*item, prefix.c_str(), prefix.size()) == 0)
            result.emplace_back(*item);
    return result;
}

}  // namespace detail
}  // namespace config
NOVAINFRA_NAMESPACE_END
