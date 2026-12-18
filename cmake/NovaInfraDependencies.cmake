# Third-party dependencies of NovaInfra.
#
# Each dependency is looked up with find_package() first. If it is missing and
# NOVAINFRA_FETCH_DEPS is ON, a pinned release is downloaded with FetchContent;
# with NOVAINFRA_FETCH_DEPS=OFF a missing dependency is a configure error, so
# air-gapped builds never touch the network.
#
# A local copy can be used without network access via the standard
# FETCHCONTENT_SOURCE_DIR_<NAME> cache variables, e.g.
#   -DFETCHCONTENT_SOURCE_DIR_FMT=/path/to/fmt-12.2.0

include_guard(GLOBAL)
include(FetchContent)

set(NOVAINFRA_FMT_MIN_VERSION 10)
set(NOVAINFRA_TOMLPLUSPLUS_MIN_VERSION 3)

# Mark the include directories of a dependency that was built from source as
# SYSTEM, so NovaInfra's warning flags (and -Werror) never apply to its headers.
function(_novainfra_mark_system)
    foreach(target IN LISTS ARGN)
        if(NOT TARGET ${target})
            continue()
        endif()

        get_target_property(aliased ${target} ALIASED_TARGET)
        if(aliased)
            set(target ${aliased})
        endif()

        get_target_property(imported ${target} IMPORTED)
        if(imported)
            continue()
        endif()

        get_target_property(includes ${target} INTERFACE_INCLUDE_DIRECTORIES)
        if(includes)
            set_target_properties(${target} PROPERTIES INTERFACE_SYSTEM_INCLUDE_DIRECTORIES "${includes}")
        endif()
    endforeach()
endfunction()

# fmt: provides fmt::fmt, linked PUBLIC by the Logger.
function(novainfra_require_fmt)
    if(NOT TARGET fmt::fmt AND NOT NOVAINFRA_FETCH_DEPS)
        find_package(fmt ${NOVAINFRA_FMT_MIN_VERSION} CONFIG REQUIRED)
    elseif(NOT TARGET fmt::fmt)
        # When fmt is built from source it must be installed next to NovaInfra,
        # because the installed Logger target refers to fmt::fmt.
        set(FMT_INSTALL ${NOVAINFRA_INSTALL})
        set(FMT_DOC OFF)
        set(FMT_TEST OFF)
        FetchContent_Declare(
            fmt
            URL https://github.com/fmtlib/fmt/archive/refs/tags/12.2.0.zip
            URL_HASH SHA256=8bc0dfbeccc1ba96dc9c0f9bf0bbc95f3c7a35308122618638c5755f389e5e72
            DOWNLOAD_EXTRACT_TIMESTAMP TRUE
            FIND_PACKAGE_ARGS ${NOVAINFRA_FMT_MIN_VERSION} CONFIG
        )
        FetchContent_MakeAvailable(fmt)

        get_target_property(_fmt_imported fmt::fmt IMPORTED)
        if(NOT _fmt_imported AND BUILD_SHARED_LIBS AND NOVAINFRA_INSTALL)
            set(NOVAINFRA_INSTALL_SHARED_FMT ON PARENT_SCOPE)
        elseif(TARGET fmt AND NOT BUILD_SHARED_LIBS)
            # Keep a static fmt's symbols out of NovaInfra's shared objects.
            set_target_properties(fmt PROPERTIES
                CXX_VISIBILITY_PRESET hidden
                VISIBILITY_INLINES_HIDDEN ON
                POSITION_INDEPENDENT_CODE ON
            )
        endif()

        _novainfra_mark_system(fmt::fmt)
    endif()

    # Source targets carry VERSION. Imported packages normally set fmt_VERSION.
    get_target_property(_version fmt::fmt VERSION)
    if(NOT _version)
        set(_version "${fmt_VERSION}")
    endif()
    if(_version AND _version VERSION_LESS NOVAINFRA_FMT_MIN_VERSION)
        message(FATAL_ERROR "Logger requires fmt >= ${NOVAINFRA_FMT_MIN_VERSION}, found ${_version}")
    endif()
    if(NOVAINFRA_INSTALL)
        if(NOT _version MATCHES "^([0-9]+)")
            message(FATAL_ERROR "Installing Logger requires fmt::fmt VERSION or fmt_VERSION")
        endif()
        set(NOVAINFRA_FMT_MAJOR "${CMAKE_MATCH_1}" PARENT_SCOPE)
    endif()
endfunction()

# toml++: header-only, used privately by Config. Provides novainfra_tomlplusplus,
# which is never installed or exported.
function(novainfra_require_tomlplusplus)
    if(TARGET novainfra_tomlplusplus)
        return()
    endif()

    if(NOVAINFRA_FETCH_DEPS)
        FetchContent_Declare(
            tomlplusplus
            URL https://raw.githubusercontent.com/marzer/tomlplusplus/v3.4.0/toml.hpp
            URL_HASH SHA256=6b5172ad4dd6519aec67b919181fa7a38a2234131e5b2afa232dfe444819783e
            DOWNLOAD_NAME toml.hpp
            DOWNLOAD_NO_EXTRACT TRUE
            FIND_PACKAGE_ARGS ${NOVAINFRA_TOMLPLUSPLUS_MIN_VERSION} CONFIG
        )
        FetchContent_MakeAvailable(tomlplusplus)
    else()
        find_package(tomlplusplus ${NOVAINFRA_TOMLPLUSPLUS_MIN_VERSION} CONFIG REQUIRED)
    endif()

    add_library(novainfra_tomlplusplus INTERFACE)
    if(TARGET tomlplusplus::tomlplusplus)
        # Distribution targets can force shared mode. Config embeds the parser
        # with exceptions disabled and only needs the package's headers.
        target_include_directories(novainfra_tomlplusplus SYSTEM INTERFACE
            "$<TARGET_PROPERTY:tomlplusplus::tomlplusplus,INTERFACE_INCLUDE_DIRECTORIES>")
    else()
        # Downloaded single header. Expose it under the same <toml++/toml.hpp>
        # path the installed package uses.
        set(_shim_dir "${CMAKE_BINARY_DIR}/_deps/tomlplusplus-shim")
        file(MAKE_DIRECTORY "${_shim_dir}/toml++")
        file(CREATE_LINK "${tomlplusplus_SOURCE_DIR}/toml.hpp" "${_shim_dir}/toml++/toml.hpp" COPY_ON_ERROR SYMBOLIC)
        target_include_directories(novainfra_tomlplusplus SYSTEM INTERFACE "${_shim_dir}")
    endif()
endfunction()

# GoogleTest: only needed for NovaInfra's own tests.
function(novainfra_require_gtest)
    if(TARGET GTest::gtest_main)
        return()
    endif()

    if(NOT NOVAINFRA_FETCH_DEPS)
        find_package(GTest REQUIRED)
        return()
    endif()

    set(INSTALL_GTEST OFF)
    set(gtest_force_shared_crt ON)
    FetchContent_Declare(
        googletest
        URL https://github.com/google/googletest/archive/refs/tags/v1.15.2.zip
        URL_HASH SHA256=f179ec217f9b3b3f3c6e8b02d3e7eda997b49e4ce26d6b235c9053bec9c0bf9f
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        FIND_PACKAGE_ARGS NAMES GTest
    )
    FetchContent_MakeAvailable(googletest)
    _novainfra_mark_system(gtest gtest_main gmock gmock_main)
endfunction()
