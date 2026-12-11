novainfra_enable_warnings()

option(NOVAINFRA_CORE_BUILD_EXAMPLES "Build core examples" ${NOVAINFRA_BUILD_EXAMPLES})

# Generated header recording version, build options and the ABI tag.
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/build_config.h.in"
    "${NOVAINFRA_GENERATED_INCLUDE_DIR}/novainfra/core/build_config.h"
    @ONLY
)

add_library(novainfra_core INTERFACE)
add_library(NovaInfra::Core ALIAS novainfra_core)

target_compile_features(novainfra_core INTERFACE cxx_std_17)
target_include_directories(novainfra_core INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${NOVAINFRA_GENERATED_INCLUDE_DIR}>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_link_libraries(novainfra_core INTERFACE Threads::Threads)

novainfra_configure_interface_library(novainfra_core Core)
novainfra_install_headers()
if(NOVAINFRA_INSTALL)
    install(
        FILES "${NOVAINFRA_GENERATED_INCLUDE_DIR}/novainfra/core/build_config.h"
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/novainfra/core"
    )
endif()

if(NOVAINFRA_BUILD_TESTS)
    add_subdirectory(tests)
endif()

if(NOVAINFRA_CORE_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()
