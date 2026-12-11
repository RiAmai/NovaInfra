cmake_minimum_required(VERSION 3.24)
project(NovaInfraInstalledConsumer LANGUAGES CXX)

# Components to request; empty means "everything installed".
set(NOVAINFRA_CONSUMER_COMPONENTS "" CACHE STRING "NovaInfra components to request")
set(NOVAINFRA_EXPECTED_VERSION "" CACHE STRING "Expected NovaInfra version")

if(NOVAINFRA_CONSUMER_COMPONENTS)
    find_package(NovaInfra ${NOVAINFRA_EXPECTED_VERSION} CONFIG REQUIRED COMPONENTS ${NOVAINFRA_CONSUMER_COMPONENTS})
else()
    find_package(NovaInfra ${NOVAINFRA_EXPECTED_VERSION} CONFIG REQUIRED)
endif()

if(NOT NovaInfra_VERSION VERSION_EQUAL NOVAINFRA_EXPECTED_VERSION)
    message(FATAL_ERROR "Found NovaInfra ${NovaInfra_VERSION}, expected ${NOVAINFRA_EXPECTED_VERSION}")
endif()

add_executable(consumer main.cpp)
set_target_properties(consumer PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)
target_compile_options(consumer PRIVATE -Wall -Wextra -Werror -pedantic-errors)
target_compile_definitions(consumer PRIVATE EXPECTED_NOVAINFRA_VERSION="${NOVAINFRA_EXPECTED_VERSION}")

foreach(module IN ITEMS Core Logger Config ThreadPool SqlitePool EventBus StateMachine)
    if(NOVAINFRA_CONSUMER_COMPONENTS AND NOT module STREQUAL "Core" AND NOT module IN_LIST NOVAINFRA_CONSUMER_COMPONENTS)
        continue()
    endif()
    if(TARGET NovaInfra::${module})
        target_link_libraries(consumer PRIVATE NovaInfra::${module})
        string(TOUPPER "${module}" module_upper)
        target_compile_definitions(consumer PRIVATE CONSUMER_${module_upper})
    endif()
endforeach()
