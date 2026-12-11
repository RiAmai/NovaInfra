include_guard(GLOBAL)
include(GenerateExportHeader)
include(GNUInstallDirs)

# Map a renamed cache variable onto its new name (0.1 -> 0.2 option rename).
function(novainfra_migrate_option old new type)
    if(NOT DEFINED ${old})
        return()
    endif()

    message(DEPRECATION "NovaInfra: ${old} was renamed to ${new}; please update your build scripts.")
    if(NOT DEFINED CACHE{${new}})
        set(${new} "${${old}}" CACHE ${type} "Migrated from ${old}")
    endif()
endfunction()

# Warning flags for NovaInfra's own code. Applied per module directory with
# add_compile_options(), so they never become usage requirements of an
# installed target and never reach third-party code.
set(NOVAINFRA_WARNING_FLAGS
    -Wall
    -Wextra
    -Wpedantic
    -Wshadow
    -Wconversion
    -Wno-sign-conversion
)

macro(novainfra_enable_warnings)
    add_compile_options(${NOVAINFRA_WARNING_FLAGS})
    if(NOVAINFRA_WARNINGS_AS_ERRORS)
        add_compile_options(-Werror)
    endif()
endmacro()

# Install a module's public headers (include/novainfra/<module>/...).
function(novainfra_install_headers)
    if(NOVAINFRA_INSTALL)
        install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/include/novainfra" DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
    endif()
endfunction()

# Shared settings for a compiled NovaInfra library:
#  - EXPORT_NAME (NovaInfra::<ExportName>), VERSION and SOVERSION
#  - hidden symbol visibility; public API is marked with the generated
#    NOVAINFRA_<MODULE>_API macro from <novainfra/<module>/export.h>
#  - install and export rules
#
# Inline functions keep default visibility (no -fvisibility-inlines-hidden) so
# that function-local statics in inline members of exported classes, such as
# Registry::instance(), stay unique across shared objects.
function(novainfra_configure_library target export_name)
    string(REPLACE "novainfra_" "" module "${target}")
    string(TOUPPER "${target}" upper)
    set(export_header "${NOVAINFRA_GENERATED_INCLUDE_DIR}/novainfra/${module}/export.h")

    set_target_properties(${target} PROPERTIES
        EXPORT_NAME ${export_name}
        VERSION ${PROJECT_VERSION}
        SOVERSION ${NOVAINFRA_SOVERSION}
        CXX_VISIBILITY_PRESET hidden
    )

    generate_export_header(${target}
        BASE_NAME ${upper}
        EXPORT_MACRO_NAME ${upper}_API
        EXPORT_FILE_NAME "${export_header}"
    )
    target_include_directories(${target} PUBLIC $<BUILD_INTERFACE:${NOVAINFRA_GENERATED_INCLUDE_DIR}>)

    get_target_property(type ${target} TYPE)
    if(type STREQUAL "STATIC_LIBRARY")
        target_compile_definitions(${target} PUBLIC ${upper}_STATIC_DEFINE)
    endif()

    if(NOVAINFRA_INSTALL)
        install(TARGETS ${target}
            EXPORT NovaInfraTargets
            ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
            LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
            RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
            INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
        )
        install(FILES "${export_header}" DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/novainfra/${module}")
    endif()
endfunction()

# Header-only module: export name and install rules only.
function(novainfra_configure_interface_library target export_name)
    set_target_properties(${target} PROPERTIES EXPORT_NAME ${export_name})
    if(NOVAINFRA_INSTALL)
        install(TARGETS ${target} EXPORT NovaInfraTargets INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
    endif()
endfunction()
