cmake_minimum_required(VERSION 3.24)
project(NovaMonitor LANGUAGES CXX)

find_package(NovaInfra CONFIG REQUIRED COMPONENTS Config Logger ThreadPool EventBus StateMachine SqlitePool)
include(CTest)
include(GNUInstallDirs)

add_executable(novamonitor main.cpp metrics.cpp settings.cpp storage.cpp)
target_compile_features(novamonitor PRIVATE cxx_std_17)
target_compile_options(novamonitor PRIVATE -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror)
target_link_libraries(novamonitor PRIVATE NovaInfra::Config NovaInfra::Logger NovaInfra::ThreadPool
    NovaInfra::EventBus NovaInfra::StateMachine NovaInfra::SqlitePool)
install(TARGETS novamonitor RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES novamonitor.service novamonitor.toml DESTINATION ${CMAKE_INSTALL_DATADIR}/novamonitor)

if(BUILD_TESTING)
    add_executable(novamonitor_metrics_tests tests/metrics_tests.cpp metrics.cpp)
    target_compile_features(novamonitor_metrics_tests PRIVATE cxx_std_17)
    target_include_directories(novamonitor_metrics_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    add_test(NAME NovaMonitor.Metrics COMMAND novamonitor_metrics_tests)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    add_test(NAME NovaMonitor.Integration
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration.py $<TARGET_FILE:novamonitor>)
    set_tests_properties(NovaMonitor.Integration PROPERTIES TIMEOUT 60)
endif()
