// Level enumerators must not collide with common DEBUG / ERROR macros, and the
// deprecated 0.1 spellings must keep compiling where no such macro exists.
#define DEBUG 1
#define ERROR 0

#include <novainfra/logger/log.h>

#if defined(__GNUC__)
#  pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif

int main()
{
    using novainfra::log::Level;
    static_assert(Level::Debug != Level::Error, "renamed enumerators are distinct");
    static_assert(Level::INFO == Level::Info, "deprecated alias still available");
    static_assert(Level::WARN == Level::Warn, "deprecated alias still available");
    return DEBUG - 1 + ERROR;
}
