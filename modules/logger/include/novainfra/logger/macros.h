#pragma once

#include <novainfra/logger/global.h>
#include <novainfra/logger/types.h>

#ifndef NOVAINFRA_LOG_ACTIVE_LEVEL
#  define NOVAINFRA_LOG_ACTIVE_LEVEL NOVAINFRA_LOG_LEVEL_TRACE
#endif

// NOVAINFRA_LOG_<LEVEL>(...) use the default logger. They first test a global
// level gate, so when the level is filtered out the arguments are not
// evaluated and the Registry is not touched. NOVAINFRA_LOGGER_<LEVEL>(logger,
// ...) always evaluate their arguments.

#ifndef NOVAINFRA_LOG_FUNCTION
#  define NOVAINFRA_LOG_FUNCTION __func__
#endif

#ifndef NOVAINFRA_LOG_NO_SOURCE_LOC
#  define NOVAINFRA_LOGGER_CALL(logger, level, ...)                                                          \
      (logger)->log(novainfra::log::SourceLocation::fromStatic(__FILE__, __LINE__, NOVAINFRA_LOG_FUNCTION),  \
                    level, __VA_ARGS__)
#else
#  define NOVAINFRA_LOGGER_CALL(logger, level, ...)                                                          \
      (logger)->log(novainfra::log::SourceLocation{}, level, __VA_ARGS__)
#endif

#if NOVAINFRA_LOG_ACTIVE_LEVEL <= NOVAINFRA_LOG_LEVEL_TRACE
#  define NOVAINFRA_LOGGER_TRACE(logger, ...)                                                                \
      NOVAINFRA_LOGGER_CALL(logger, novainfra::log::Level::Trace, __VA_ARGS__)
#  define NOVAINFRA_LOG_TRACE(...)                                                                     \
      (novainfra::log::detail::defaultLoggerMayLog(novainfra::log::Level::Trace)                    \
           ? NOVAINFRA_LOGGER_TRACE(novainfra::log::defaultLogger(), __VA_ARGS__)                 \
           : (void)0)
#else
#  define NOVAINFRA_LOGGER_TRACE(logger, ...) (void)0
#  define NOVAINFRA_LOG_TRACE(...)            (void)0
#endif

#if NOVAINFRA_LOG_ACTIVE_LEVEL <= NOVAINFRA_LOG_LEVEL_DEBUG
#  define NOVAINFRA_LOGGER_DEBUG(logger, ...)                                                                \
      NOVAINFRA_LOGGER_CALL(logger, novainfra::log::Level::Debug, __VA_ARGS__)
#  define NOVAINFRA_LOG_DEBUG(...)                                                                     \
      (novainfra::log::detail::defaultLoggerMayLog(novainfra::log::Level::Debug)                    \
           ? NOVAINFRA_LOGGER_DEBUG(novainfra::log::defaultLogger(), __VA_ARGS__)                 \
           : (void)0)
#else
#  define NOVAINFRA_LOGGER_DEBUG(logger, ...) (void)0
#  define NOVAINFRA_LOG_DEBUG(...)            (void)0
#endif

#if NOVAINFRA_LOG_ACTIVE_LEVEL <= NOVAINFRA_LOG_LEVEL_INFO
#  define NOVAINFRA_LOGGER_INFO(logger, ...)                                                                 \
      NOVAINFRA_LOGGER_CALL(logger, novainfra::log::Level::Info, __VA_ARGS__)
#  define NOVAINFRA_LOG_INFO(...)                                                                     \
      (novainfra::log::detail::defaultLoggerMayLog(novainfra::log::Level::Info)                    \
           ? NOVAINFRA_LOGGER_INFO(novainfra::log::defaultLogger(), __VA_ARGS__)                 \
           : (void)0)
#else
#  define NOVAINFRA_LOGGER_INFO(logger, ...) (void)0
#  define NOVAINFRA_LOG_INFO(...)            (void)0
#endif

#if NOVAINFRA_LOG_ACTIVE_LEVEL <= NOVAINFRA_LOG_LEVEL_WARN
#  define NOVAINFRA_LOGGER_WARN(logger, ...)                                                                 \
      NOVAINFRA_LOGGER_CALL(logger, novainfra::log::Level::Warn, __VA_ARGS__)
#  define NOVAINFRA_LOG_WARN(...)                                                                     \
      (novainfra::log::detail::defaultLoggerMayLog(novainfra::log::Level::Warn)                    \
           ? NOVAINFRA_LOGGER_WARN(novainfra::log::defaultLogger(), __VA_ARGS__)                 \
           : (void)0)
#else
#  define NOVAINFRA_LOGGER_WARN(logger, ...) (void)0
#  define NOVAINFRA_LOG_WARN(...)            (void)0
#endif

#if NOVAINFRA_LOG_ACTIVE_LEVEL <= NOVAINFRA_LOG_LEVEL_ERROR
#  define NOVAINFRA_LOGGER_ERROR(logger, ...)                                                                \
      NOVAINFRA_LOGGER_CALL(logger, novainfra::log::Level::Error, __VA_ARGS__)
#  define NOVAINFRA_LOG_ERROR(...)                                                                     \
      (novainfra::log::detail::defaultLoggerMayLog(novainfra::log::Level::Error)                    \
           ? NOVAINFRA_LOGGER_ERROR(novainfra::log::defaultLogger(), __VA_ARGS__)                 \
           : (void)0)
#else
#  define NOVAINFRA_LOGGER_ERROR(logger, ...) (void)0
#  define NOVAINFRA_LOG_ERROR(...)            (void)0
#endif

#if NOVAINFRA_LOG_ACTIVE_LEVEL <= NOVAINFRA_LOG_LEVEL_CRITICAL
#  define NOVAINFRA_LOGGER_CRITICAL(logger, ...)                                                             \
      NOVAINFRA_LOGGER_CALL(logger, novainfra::log::Level::Critical, __VA_ARGS__)
#  define NOVAINFRA_LOG_CRITICAL(...)                                                                     \
      (novainfra::log::detail::defaultLoggerMayLog(novainfra::log::Level::Critical)                    \
           ? NOVAINFRA_LOGGER_CRITICAL(novainfra::log::defaultLogger(), __VA_ARGS__)                 \
           : (void)0)
#else
#  define NOVAINFRA_LOGGER_CRITICAL(logger, ...) (void)0
#  define NOVAINFRA_LOG_CRITICAL(...)            (void)0
#endif
