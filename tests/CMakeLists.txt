# Integration tests for the installed package and for add_subdirectory()
# consumption. They run the real `cmake --install` + `find_package()` flow, so
# broken package config files fail CI instead of failing downstream teams.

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
set(_novainfra_consumer_variants "all:")
if("Logger" IN_LIST NOVAINFRA_BUILT_COMPONENTS)
    list(APPEND _novainfra_consumer_variants "logger:Logger")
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
            --test-command consumer
    )
    set_tests_properties(Package.Consumer.${_name} PROPERTIES FIXTURES_REQUIRED novainfra_installed)
endforeach()

# Requesting a component that does not exist must fail find_package().
add_test(NAME Package.MissingComponentFails
    COMMAND "${CMAKE_CTEST_COMMAND}"
        --build-and-test
        "${CMAKE_CURRENT_SOURCE_DIR}/package_consumer"
        "${_novainfra_pkg_dir}/consumer-missing"
        --build-generator "${CMAKE_GENERATOR}"
        --build-options
            "-DCMAKE_PREFIX_PATH=${_novainfra_consumer_prefix_path}"
            "-DNOVAINFRA_EXPECTED_VERSION=${PROJECT_VERSION}"
            "-DNOVAINFRA_CONSUMER_COMPONENTS=DoesNotExist"
)
set_tests_properties(Package.MissingComponentFails PROPERTIES
    FIXTURES_REQUIRED novainfra_installed
    WILL_FAIL TRUE
)

# Installed headers must not leak generic top-level directories or a
# <boost/...> / <sqlite3.h> / <fmt/...> owned by someone else.
add_test(NAME Package.InstallLayout
    COMMAND "${CMAKE_COMMAND}"
        "-DPREFIX=${_novainfra_pkg_prefix}"
        "-DINCLUDEDIR=${CMAKE_INSTALL_INCLUDEDIR}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/check_install_layout.cmake"
)
set_tests_properties(Package.InstallLayout PROPERTIES FIXTURES_REQUIRED novainfra_installed)
