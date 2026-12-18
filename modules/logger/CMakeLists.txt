novainfra_enable_warnings()

option(NOVAINFRA_LOGGER_BUILD_EXAMPLES "Build logger examples" ${NOVAINFRA_BUILD_EXAMPLES})
option(NOVAINFRA_LOGGER_BUILD_BENCHMARKS "Build logger microbenchmarks" ${NOVAINFRA_BUILD_BENCHMARKS})

file(GLOB LOGGER_PUBLIC_HEADERS RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}"
    "include/novainfra/logger/*.h"
    "include/novainfra/logger/async/*.h"
    "include/novainfra/logger/factories/*.h"
    "include/novainfra/logger/formatters/*.h"
    "include/novainfra/logger/sinks/*.h"
)
file(GLOB LOGGER_DETAIL_HEADERS "include/novainfra/logger/detail/*.h")
file(GLOB LOGGER_SRCS "src/*.cpp" "src/async/*.cpp" "src/detail/*.cpp" "src/formatters/*.cpp")

add_library(novainfra_logger ${LOGGER_SRCS} ${LOGGER_PUBLIC_HEADERS} ${LOGGER_DETAIL_HEADERS})
add_library(NovaInfra::Logger ALIAS novainfra_logger)

target_compile_features(novainfra_logger PUBLIC cxx_std_17)
target_include_directories(novainfra_logger PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_link_libraries(novainfra_logger PUBLIC NovaInfra::Core fmt::fmt Threads::Threads)

if(NOVAINFRA_NO_EXCEPTIONS)
    # fmt's header code is compiled into the logger with -fno-exceptions.
    target_compile_definitions(novainfra_logger PRIVATE FMT_USE_EXCEPTIONS=0)
endif()

# The executable's RUNPATH does not cover Logger's own dependency on fmt.
if(NOVAINFRA_INSTALL_SHARED_FMT)
    set_property(TARGET novainfra_logger APPEND PROPERTY INSTALL_RPATH "$ORIGIN")
endif()

novainfra_configure_library(novainfra_logger Logger)
novainfra_install_headers()

if(NOVAINFRA_LOGGER_BUILD_EXAMPLES)
    foreach(example IN ITEMS
        core/logger_example
        core/backtrace_example
        core/registry_example
        async/async_st_logger_example
        async/async_logger_example
        async/async_overflow_example
        sinks/rotating_file_sink_example
        sinks/file_events_example
        extensions/custom_sink_formatter_example)
        get_filename_component(name "${example}" NAME)
        string(REGEX REPLACE "_example$" "" name "${name}")
        add_executable(example_${name} examples/${example}.cpp)
        target_link_libraries(example_${name} PRIVATE NovaInfra::Logger)
    endforeach()
endif()

if(NOVAINFRA_LOGGER_BUILD_BENCHMARKS)
    add_executable(novainfra_logger_benchmarks benchmarks/logger_benchmarks.cpp)
    target_link_libraries(novainfra_logger_benchmarks PRIVATE NovaInfra::Logger Threads::Threads)
endif()

if(NOVAINFRA_BUILD_TESTS)
    if(NOVAINFRA_NO_EXCEPTIONS)
        add_executable(novainfra_logger_no_exceptions_smoke tests/smoke/no_exceptions_smoke.cpp)
        target_link_libraries(novainfra_logger_no_exceptions_smoke PRIVATE NovaInfra::Logger)
        add_test(NAME LoggerNoExceptions.Smoke COMMAND novainfra_logger_no_exceptions_smoke)
    else()
        add_subdirectory(tests)
    endif()
endif()
