novainfra_enable_warnings()

option(NOVAINFRA_EVENT_BUS_BUILD_EXAMPLES "Build event_bus examples" ${NOVAINFRA_BUILD_EXAMPLES})
option(NOVAINFRA_EVENT_BUS_BUILD_BENCHMARKS "Build event_bus microbenchmarks" ${NOVAINFRA_BUILD_BENCHMARKS})

add_library(novainfra_event_bus src/event_bus.cpp)
add_library(NovaInfra::EventBus ALIAS novainfra_event_bus)
target_compile_features(novainfra_event_bus PUBLIC cxx_std_17)
target_include_directories(novainfra_event_bus PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_link_libraries(novainfra_event_bus PUBLIC NovaInfra::Core Threads::Threads)

novainfra_configure_library(novainfra_event_bus EventBus)
novainfra_install_headers()

if(NOVAINFRA_BUILD_TESTS)
    add_subdirectory(tests)
endif()

if(NOVAINFRA_EVENT_BUS_BUILD_EXAMPLES)
    add_executable(example_event_bus examples/event_bus_example.cpp)
    target_link_libraries(example_event_bus PRIVATE NovaInfra::EventBus)

    add_executable(example_event_bus_multi_event examples/multi_event_example.cpp)
    target_link_libraries(example_event_bus_multi_event PRIVATE NovaInfra::EventBus)
endif()

if(NOVAINFRA_EVENT_BUS_BUILD_BENCHMARKS)
    add_executable(novainfra_event_bus_benchmarks benchmarks/event_bus_benchmarks.cpp)
    target_link_libraries(novainfra_event_bus_benchmarks PRIVATE NovaInfra::EventBus)

    if(NOVAINFRA_ENABLE_THREAD_POOL)
        target_link_libraries(novainfra_event_bus_benchmarks PRIVATE NovaInfra::ThreadPool)
        target_compile_definitions(novainfra_event_bus_benchmarks PRIVATE NOVAINFRA_BENCHMARK_THREAD_POOL)
    endif()
endif()
