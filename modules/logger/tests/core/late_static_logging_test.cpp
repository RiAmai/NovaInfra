// Logging from a static destructor that runs after the Registry singleton has
// been destroyed must be a harmless no-op, not a use-after-free or a null
// dereference. Run under ASan in CI.
#include <novainfra/logger/log.h>

#include <cstdio>
#include <cstdlib>

namespace {

struct LogsAtExit {
    ~LogsAtExit()
    {
        // Constructed before the Registry, so destroyed after it.
        NOVAINFRA_LOG_ERROR("from a late static destructor {}", 1);
        novainfra::log::info("free function {}", 2);
        auto logger = novainfra::log::defaultLogger();
        if (!logger) {
            std::fputs("defaultLogger() returned null after Registry destruction\n", stderr);
            std::_Exit(1);
        }
        logger->error("direct {}", 3);
        novainfra::log::flushAll();
        std::fputs("late logging survived\n", stdout);
    }
};

LogsAtExit lateLogger;

}  // namespace

int main()
{
    // Construct the Registry after `lateLogger`.
    novainfra::log::info("registry is alive");
    return 0;
}
