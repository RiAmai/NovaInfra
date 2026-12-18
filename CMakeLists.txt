cmake_minimum_required(VERSION 3.24)
project(NovaInfra VERSION 0.3.0 LANGUAGES CXX)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR "NovaInfra only supports Linux")
endif()

list(APPEND CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

# ---------------------------------------------------------------------------
# Options. Everything is prefixed with NOVAINFRA_; tests, examples and install
# rules default to ON only when NovaInfra is the top-level project, so
# add_subdirectory()/FetchContent consumers get just the libraries.
# ---------------------------------------------------------------------------
include(NovaInfraHelpers)

# Options renamed in 0.2.
novainfra_migrate_option(MODULES_LOGGER_ENABLE NOVAINFRA_ENABLE_LOGGER BOOL)
novainfra_migrate_option(MODULES_EVENT_BUS_ENABLE NOVAINFRA_ENABLE_EVENT_BUS BOOL)
novainfra_migrate_option(MODULES_CONFIG_ENABLE NOVAINFRA_ENABLE_CONFIG BOOL)
novainfra_migrate_option(MODULES_THREAD_POOL_ENABLE NOVAINFRA_ENABLE_THREAD_POOL BOOL)
novainfra_migrate_option(MODULES_SQLITE_POOL_ENABLE NOVAINFRA_ENABLE_SQLITE_POOL BOOL)
novainfra_migrate_option(MODULES_STATE_MACHINE_ENABLE NOVAINFRA_ENABLE_STATE_MACHINE BOOL)
novainfra_migrate_option(SQLITE_BACKEND NOVAINFRA_SQLITE_BACKEND STRING)
novainfra_migrate_option(SQLCIPHER_CRYPTO NOVAINFRA_SQLCIPHER_CRYPTO STRING)
novainfra_migrate_option(BUILD_BENCHMARKS NOVAINFRA_BUILD_BENCHMARKS BOOL)
if(DEFINED ENABLE_SANITIZERS)
    message(DEPRECATION "NovaInfra: ENABLE_SANITIZERS was removed; use NOVAINFRA_SANITIZER=ADDRESS.")
    if(ENABLE_SANITIZERS AND NOT DEFINED CACHE{NOVAINFRA_SANITIZER})
        set(NOVAINFRA_SANITIZER "ADDRESS" CACHE STRING "Migrated from ENABLE_SANITIZERS")
    endif()
endif()

# Modules
option(NOVAINFRA_ENABLE_LOGGER "Build the Logger module" ON)
option(NOVAINFRA_ENABLE_EVENT_BUS "Build the EventBus module" ON)
option(NOVAINFRA_ENABLE_CONFIG "Build the Config module" ON)
option(NOVAINFRA_ENABLE_THREAD_POOL "Build the ThreadPool module" ON)
option(NOVAINFRA_ENABLE_SQLITE_POOL "Build the SqlitePool module" ON)
option(NOVAINFRA_ENABLE_STATE_MACHINE "Build the StateMachine module" ON)

# Project infrastructure
if(PROJECT_IS_TOP_LEVEL)
    include(CTest)
    set(_novainfra_tests_default ${BUILD_TESTING})
else()
    set(_novainfra_tests_default OFF)
endif()
option(NOVAINFRA_BUILD_TESTS "Build NovaInfra tests" ${_novainfra_tests_default})
option(NOVAINFRA_BUILD_EXAMPLES "Build NovaInfra examples" ${PROJECT_IS_TOP_LEVEL})
option(NOVAINFRA_BUILD_BENCHMARKS "Build NovaInfra microbenchmarks" OFF)
option(NOVAINFRA_INSTALL "Generate NovaInfra install rules" ${PROJECT_IS_TOP_LEVEL})
option(NOVAINFRA_FETCH_DEPS "Download missing third-party dependencies with FetchContent" ON)
option(NOVAINFRA_WARNINGS_AS_ERRORS "Treat warnings in NovaInfra code as errors" OFF)
option(NOVAINFRA_ENABLE_IPO "Enable interprocedural optimization for Release builds" OFF)
# Editors (clangd, VS Code C/C++) read compile_commands.json; generate it by
# default in a top-level checkout. Pass -DCMAKE_EXPORT_COMPILE_COMMANDS=OFF to
# opt out.
# CMake itself creates an empty cache entry (initialised from the environment
# variable of the same name), so test for an empty value, not for definedness.
if(PROJECT_IS_TOP_LEVEL AND "$CACHE{CMAKE_EXPORT_COMPILE_COMMANDS}" STREQUAL "")
    set(CMAKE_EXPORT_COMPILE_COMMANDS ON CACHE BOOL "Generate compile_commands.json" FORCE)
endif()
set(NOVAINFRA_SANITIZER "NONE" CACHE STRING "Sanitizer for NovaInfra's own build: NONE | ADDRESS (ASan+UBSan) | THREAD")
set_property(CACHE NOVAINFRA_SANITIZER PROPERTY STRINGS NONE ADDRESS THREAD)

# Build configuration recorded in <novainfra/core/build_config.h>. These change
# public header code, so they are part of the ABI tag.
option(NOVAINFRA_NO_EXCEPTIONS "Build NovaInfra without C++ exceptions" OFF)
option(NOVAINFRA_NO_TZ_OFFSET "Omit %z timezone offset" OFF)
option(NOVAINFRA_PREVENT_CHILD_FD "Open log files with O_CLOEXEC so child processes do not inherit them" ON)
option(NOVAINFRA_NO_THREAD_ID "Disable thread-id queries on log calls" OFF)
option(NOVAINFRA_NO_TLS "Disable thread-local storage" OFF)
option(NOVAINFRA_CLOCK_COARSE "Use CLOCK_REALTIME_COARSE" OFF)

if(NOVAINFRA_BUILD_TESTS AND NOT PROJECT_IS_TOP_LEVEL)
    enable_testing()
endif()

# ---------------------------------------------------------------------------
# Versioning. While the major version is 0, every minor release may break the
# API/ABI, so the minor version is part of SOVERSION and of the ABI tag.
# ---------------------------------------------------------------------------
if(PROJECT_VERSION_MAJOR EQUAL 0)
    set(NOVAINFRA_SOVERSION "0.${PROJECT_VERSION_MINOR}")
    set(NOVAINFRA_ABI_TAG "v0_${PROJECT_VERSION_MINOR}")
else()
    set(NOVAINFRA_SOVERSION "${PROJECT_VERSION_MAJOR}")
    set(NOVAINFRA_ABI_TAG "v${PROJECT_VERSION_MAJOR}")
endif()

foreach(_novainfra_abi_option IN ITEMS
    NO_EXCEPTIONS:noexc
    NO_TLS:notls
    NO_THREAD_ID:notid
    CLOCK_COARSE:coarse
    NO_TZ_OFFSET:notz)
    string(REPLACE ":" ";" _novainfra_abi_pair "${_novainfra_abi_option}")
    list(GET _novainfra_abi_pair 0 _novainfra_abi_name)
    list(GET _novainfra_abi_pair 1 _novainfra_abi_suffix)
    if(NOVAINFRA_${_novainfra_abi_name})
        string(APPEND NOVAINFRA_ABI_TAG "_${_novainfra_abi_suffix}")
    endif()
endforeach()
# Default ON: only the opt-out is part of the tag, so default builds stay "v0_N".
if(NOT NOVAINFRA_PREVENT_CHILD_FD)
    string(APPEND NOVAINFRA_ABI_TAG "_inheritfd")
endif()

set(NOVAINFRA_GENERATED_INCLUDE_DIR "${PROJECT_BINARY_DIR}/generated/include")

# ---------------------------------------------------------------------------
# Flags for NovaInfra's own build only. Directory-scoped, so they apply to
# NovaInfra's targets (and dependencies built from source) but are never
# exported to consumers.
# ---------------------------------------------------------------------------
if(NOT NOVAINFRA_SANITIZER MATCHES "^(NONE|ADDRESS|THREAD)$")
    message(FATAL_ERROR "Unknown NOVAINFRA_SANITIZER: ${NOVAINFRA_SANITIZER}")
endif()

set(NOVAINFRA_SANITIZER_FLAGS "")
if(NOVAINFRA_SANITIZER STREQUAL "ADDRESS")
    set(NOVAINFRA_SANITIZER_FLAGS -fsanitize=address,undefined -fno-omit-frame-pointer)
elseif(NOVAINFRA_SANITIZER STREQUAL "THREAD")
    set(NOVAINFRA_SANITIZER_FLAGS -fsanitize=thread -fno-omit-frame-pointer)
endif()

if(NOVAINFRA_SANITIZER_FLAGS)
    add_compile_options(${NOVAINFRA_SANITIZER_FLAGS})
    add_link_options(${NOVAINFRA_SANITIZER_FLAGS})
    # GCC's -Wmaybe-uninitialized reports false positives in libstdc++
    # (std::function / std::regex) once sanitizers change inlining.
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        add_compile_options(-Wno-maybe-uninitialized)
    endif()
    if(NOVAINFRA_INSTALL AND NOT PROJECT_IS_TOP_LEVEL)
        message(WARNING "NovaInfra: sanitizer builds are meant for NovaInfra's own tests; installed "
                        "libraries require consumers to link the sanitizer runtime too.")
    endif()
endif()

if(NOVAINFRA_NO_EXCEPTIONS)
    add_compile_options(-fno-exceptions)
endif()

if(NOVAINFRA_ENABLE_IPO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT NOVAINFRA_IPO_SUPPORTED OUTPUT NOVAINFRA_IPO_ERROR LANGUAGES CXX)
    if(NOT NOVAINFRA_IPO_SUPPORTED)
        message(FATAL_ERROR "NOVAINFRA_ENABLE_IPO is not supported: ${NOVAINFRA_IPO_ERROR}")
    endif()
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
endif()

# ---------------------------------------------------------------------------
# Dependencies
# ---------------------------------------------------------------------------
include(NovaInfraDependencies)
find_package(Threads REQUIRED)

if(NOVAINFRA_ENABLE_LOGGER)
    novainfra_require_fmt()
endif()
if(NOVAINFRA_ENABLE_CONFIG)
    novainfra_require_tomlplusplus()
endif()
if(NOVAINFRA_BUILD_TESTS)
    novainfra_require_gtest()
    include(GoogleTest)
endif()

# ---------------------------------------------------------------------------
# Modules
# ---------------------------------------------------------------------------
set(NOVAINFRA_BUILT_COMPONENTS Core)
add_subdirectory(modules/core)

foreach(_novainfra_module IN ITEMS
    LOGGER:logger:Logger
    EVENT_BUS:event_bus:EventBus
    CONFIG:config:Config
    THREAD_POOL:thread_pool:ThreadPool
    SQLITE_POOL:sqlite_pool:SqlitePool
    STATE_MACHINE:state_machine:StateMachine)
    string(REPLACE ":" ";" _novainfra_module "${_novainfra_module}")
    list(GET _novainfra_module 0 _novainfra_option)
    list(GET _novainfra_module 1 _novainfra_dir)
    list(GET _novainfra_module 2 _novainfra_component)
    if(NOVAINFRA_ENABLE_${_novainfra_option})
        add_subdirectory(modules/${_novainfra_dir})
        list(APPEND NOVAINFRA_BUILT_COMPONENTS ${_novainfra_component})
    endif()
endforeach()

# ---------------------------------------------------------------------------
# Package
# ---------------------------------------------------------------------------
if(NOVAINFRA_INSTALL)
    set(NOVAINFRA_INSTALL_CMAKEDIR "${CMAKE_INSTALL_LIBDIR}/cmake/NovaInfra")
    configure_package_config_file(
        cmake/NovaInfraConfig.cmake.in
        "${CMAKE_CURRENT_BINARY_DIR}/NovaInfraConfig.cmake"
        INSTALL_DESTINATION "${NOVAINFRA_INSTALL_CMAKEDIR}"
    )
    # 0.x releases are only compatible within the same minor version.
    if(PROJECT_VERSION_MAJOR EQUAL 0)
        set(_novainfra_compatibility SameMinorVersion)
    else()
        set(_novainfra_compatibility SameMajorVersion)
    endif()
    write_basic_package_version_file(
        "${CMAKE_CURRENT_BINARY_DIR}/NovaInfraConfigVersion.cmake"
        VERSION ${PROJECT_VERSION}
        COMPATIBILITY ${_novainfra_compatibility}
    )

    foreach(_component IN LISTS NOVAINFRA_BUILT_COMPONENTS)
        install(EXPORT NovaInfra${_component}Targets
            FILE NovaInfra${_component}Targets.cmake
            NAMESPACE NovaInfra::
            DESTINATION "${NOVAINFRA_INSTALL_CMAKEDIR}")
    endforeach()
    install(
        FILES
        "${CMAKE_CURRENT_BINARY_DIR}/NovaInfraConfig.cmake"
        "${CMAKE_CURRENT_BINARY_DIR}/NovaInfraConfigVersion.cmake"
        DESTINATION "${NOVAINFRA_INSTALL_CMAKEDIR}"
    )
    install(
        FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE"
        "${CMAKE_CURRENT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md"
        DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/NovaInfra"
    )
endif()

if(NOVAINFRA_BUILD_EXAMPLES AND NOT NOVAINFRA_NO_EXCEPTIONS)
    add_subdirectory(examples/combinations)
endif()

if(NOVAINFRA_BUILD_TESTS)
    add_subdirectory(tests)
endif()

# Editors look for build/compile_commands.json. For any other build directory
# (for example build/<preset>), point that path at this tree's database: once at
# configure time, and again on every build, so it follows whichever build
# directory was built last.
if(PROJECT_IS_TOP_LEVEL AND CMAKE_EXPORT_COMPILE_COMMANDS
   AND NOT CMAKE_BINARY_DIR STREQUAL "${PROJECT_SOURCE_DIR}/build")
    set(_novainfra_cc_db "${CMAKE_BINARY_DIR}/compile_commands.json")
    set(_novainfra_cc_link "${PROJECT_SOURCE_DIR}/build/compile_commands.json")
    file(MAKE_DIRECTORY "${PROJECT_SOURCE_DIR}/build")
    file(CREATE_LINK "${_novainfra_cc_db}" "${_novainfra_cc_link}"
        RESULT _novainfra_link_result SYMBOLIC)
    add_custom_target(novainfra_link_compile_commands ALL
        COMMAND "${CMAKE_COMMAND}" -E create_symlink "${_novainfra_cc_db}" "${_novainfra_cc_link}"
        COMMENT "Linking build/compile_commands.json to ${CMAKE_BINARY_DIR}"
        VERBATIM
    )
endif()
