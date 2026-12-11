# Fails if the installed include directory contains anything other than
# novainfra/ (plus fmt/ when fmt was built from source alongside NovaInfra).
#   cmake -DPREFIX=<prefix> -DINCLUDEDIR=include -P check_install_layout.cmake

cmake_minimum_required(VERSION 3.24)

file(GLOB entries RELATIVE "${PREFIX}/${INCLUDEDIR}" "${PREFIX}/${INCLUDEDIR}/*")

set(allowed novainfra fmt)
set(unexpected "")
foreach(entry IN LISTS entries)
    if(NOT entry IN_LIST allowed)
        list(APPEND unexpected "${entry}")
    endif()
endforeach()

if(unexpected)
    message(FATAL_ERROR "Unexpected top-level install entries in ${PREFIX}/${INCLUDEDIR}: ${unexpected}")
endif()

if(NOT EXISTS "${PREFIX}/${INCLUDEDIR}/novainfra/core/build_config.h")
    message(FATAL_ERROR "novainfra/core/build_config.h was not installed")
endif()

file(GLOB_RECURSE leaked_fmt "${PREFIX}/${INCLUDEDIR}/novainfra/*/fmt/*")
if(leaked_fmt)
    message(FATAL_ERROR "A private copy of fmt was installed under novainfra/: ${leaked_fmt}")
endif()

message(STATUS "Install layout OK: ${entries}")
