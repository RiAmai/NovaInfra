if(TARGET NovaInfra::ThreadPool AND TARGET NovaInfra::EventBus)
    novainfra_enable_warnings()
    add_executable(novainfra_pool_bus_tests pool_bus_tests.cpp)
    target_link_libraries(novainfra_pool_bus_tests PRIVATE
        NovaInfra::ThreadPool NovaInfra::EventBus GTest::gtest_main)
    gtest_discover_tests(novainfra_pool_bus_tests DISCOVERY_MODE PRE_TEST)
endif()

if(NOT NOVAINFRA_INSTALL)
    return()
endif()

# Installed package tests exercise the same discovery path as external applications.

set(_novainfra_pkg_dir "${CMAKE_CURRENT_BINARY_DIR}/package")
set(_novainfra_pkg_prefix "${_novainfra_pkg_dir}/prefix")

# Install this build tree into a private prefix.
add_test(NAME Package.Install
    COMMAND "${CMAKE_COMMAND}" --install "${PROJECT_BINARY_DIR}" --prefix "${_novainfra_pkg_prefix}" --config $<CONFIG>
)
set_tests_properties(Package.Install PROPERTIES FIXTURES_SETUP novainfra_installed)

# Consumers search the private prefix first, then wherever NovaInfra itself
# found its dependencies (e.g. a system fmt when NOVAINFRA_FETCH_DEPS=OFF).
set(_novainfra_consumer_prefix_path "${_novainfra_pkg_prefix}" ${CMAKE_PREFIX_PATH})
string(REPLACE ";" "$<SEMICOLON>" _novainfra_consumer_prefix_path "${_novainfra_consumer_prefix_path}")

# Sanitizer flags are deliberately not exported, so a consumer of a sanitized
# NovaInfra must enable the same sanitizer itself (it needs the runtime).
string(REPLACE ";" " " _novainfra_consumer_flags "${NOVAINFRA_SANITIZER_FLAGS}")

# Consumers: all components, then a single component through COMPONENTS.
set(_novainfra_consumer_variants "all:" "core_only:Core")
if("Logger" IN_LIST NOVAINFRA_BUILT_COMPONENTS)
    list(APPEND _novainfra_consumer_variants "logger:Logger")
endif()
if("SqlitePool" IN_LIST NOVAINFRA_BUILT_COMPONENTS)
    list(APPEND _novainfra_consumer_variants "sqlite:SqlitePool")
endif()
if("ThreadPool" IN_LIST NOVAINFRA_BUILT_COMPONENTS AND "EventBus" IN_LIST NOVAINFRA_BUILT_COMPONENTS)
    list(APPEND _novainfra_consumer_variants "pool_bus:ThreadPool|EventBus")
endif()

foreach(_variant IN LISTS _novainfra_consumer_variants)
    string(REPLACE ":" ";" _variant "${_variant}")
    list(GET _variant 0 _name)
    list(LENGTH _variant _len)
    set(_components "")
    if(_len GREATER 1)
        list(GET _variant 1 _components)
        string(REPLACE "|" ";" _components "${_components}")
    endif()

    string(REPLACE ";" "$<SEMICOLON>" _components "${_components}")
    add_test(NAME Package.Consumer.${_name}
        COMMAND "${CMAKE_CTEST_COMMAND}"
            --build-and-test
            "${CMAKE_CURRENT_SOURCE_DIR}/package_consumer"
            "${_novainfra_pkg_dir}/consumer-${_name}"
            --build-generator "${CMAKE_GENERATOR}"
            --build-options
                "-DCMAKE_PREFIX_PATH=${_novainfra_consumer_prefix_path}"
                "-DCMAKE_BUILD_TYPE=$<CONFIG>"
                "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
                "-DCMAKE_CXX_FLAGS=${_novainfra_consumer_flags}"
                "-DCMAKE_EXE_LINKER_FLAGS=${_novainfra_consumer_flags}"
                "-DNOVAINFRA_EXPECTED_VERSION=${PROJECT_VERSION}"
                "-DNOVAINFRA_CONSUMER_COMPONENTS=${_components}"
                "-DNOVAINFRA_ISOLATE_DEPENDENCIES=$<STREQUAL:${_name},core_only>"
            --test-command consumer
    )
    set_tests_properties(Package.Consumer.${_name} PROPERTIES FIXTURES_REQUIRED novainfra_installed)
endforeach()

function(novainfra_test_unavailable name component)
    add_test(NAME Package.Unavailable.${name}
        COMMAND "${CMAKE_COMMAND}" -S "${CMAKE_CURRENT_SOURCE_DIR}/package_consumer"
            -B "${_novainfra_pkg_dir}/unavailable-${name}" -G "${CMAKE_GENERATOR}"
            "-DCMAKE_PREFIX_PATH=${_novainfra_consumer_prefix_path}"
            "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
            "-DNOVAINFRA_CONSUMER_COMPONENTS=${component}"
            -DNOVAINFRA_EXPECT_UNAVAILABLE=ON ${ARGN})
    set_tests_properties(Package.Unavailable.${name} PROPERTIES FIXTURES_REQUIRED novainfra_installed)
endfunction()

novainfra_test_unavailable(Missing DoesNotExist)
novainfra_test_unavailable(OFF OFF)
if("Logger" IN_LIST NOVAINFRA_BUILT_COMPONENTS)
    # A second lookup must not mask a preloaded target from another fmt ABI.
    novainfra_test_unavailable(Logger Logger -Dfmt_VERSION=9.1.0)
    math(EXPR _other_fmt_major "${NOVAINFRA_FMT_MAJOR} + 1")
    novainfra_test_unavailable(LoggerAbi Logger "-DNOVAINFRA_TEST_FMT_TARGET_VERSION=${_other_fmt_major}.0.0")
endif()

function(novainfra_test_combination name target)
    add_test(NAME Package.${name}
        COMMAND "${CMAKE_CTEST_COMMAND}" --build-and-test
            "${PROJECT_SOURCE_DIR}/examples/combinations" "${_novainfra_pkg_dir}/${target}"
            --build-generator "${CMAKE_GENERATOR}"
            --build-target ${target}
            --build-options
                "-DCMAKE_PREFIX_PATH=${_novainfra_consumer_prefix_path}"
                "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
                "-DCMAKE_CXX_FLAGS=${_novainfra_consumer_flags}"
                ${ARGN}
            --test-command ${target})
    set_tests_properties(Package.${name} PROPERTIES FIXTURES_REQUIRED novainfra_installed)
endfunction()

# Run an independent pair even if the optional Logger and SQLite providers are missing.
if(TARGET NovaInfra::ThreadPool AND TARGET NovaInfra::EventBus AND NOT NOVAINFRA_NO_EXCEPTIONS)
    novainfra_test_combination(CombinationsIsolated combination_pool_bus
        -DCMAKE_DISABLE_FIND_PACKAGE_fmt=ON
        -DCMAKE_DISABLE_FIND_PACKAGE_SQLite3=ON
        -DCMAKE_DISABLE_FIND_PACKAGE_PkgConfig=ON)
endif()

# The executable does not call fmt directly. Logger must resolve it on its own.
if(NOVAINFRA_INSTALL_SHARED_FMT AND TARGET NovaInfra::Config AND NOT NOVAINFRA_NO_EXCEPTIONS)
    novainfra_test_combination(ConfigLoggerAsNeeded combination_config_logger
        -DCMAKE_EXE_LINKER_FLAGS=-Wl,--as-needed)
endif()

# Installed headers must not leak generic top-level directories or a
# <boost/...> / <sqlite3.h> / <fmt/...> owned by someone else.
add_test(NAME Package.InstallLayout
    COMMAND "${CMAKE_COMMAND}"
        "-DPREFIX=${_novainfra_pkg_prefix}"
        "-DINCLUDEDIR=${CMAKE_INSTALL_INCLUDEDIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/check_install_layout.cmake"
)
set_tests_properties(Package.InstallLayout PROPERTIES FIXTURES_REQUIRED novainfra_installed)
