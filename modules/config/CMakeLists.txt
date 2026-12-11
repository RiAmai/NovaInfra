novainfra_enable_warnings()

option(NOVAINFRA_CONFIG_BUILD_EXAMPLES "Build config examples" ${NOVAINFRA_BUILD_EXAMPLES})
option(NOVAINFRA_CONFIG_BUILD_TOOLS "Build config tools" OFF)
option(NOVAINFRA_CONFIG_BUILD_BENCHMARKS "Build config microbenchmarks" ${NOVAINFRA_BUILD_BENCHMARKS})

file(GLOB CONFIG_PUBLIC_HEADERS "include/novainfra/config/*.h")
add_library(novainfra_config
    src/config_manager.cpp
    src/environment.cpp
    src/error.cpp
    src/schema.cpp
    src/value.cpp
    ${CONFIG_PUBLIC_HEADERS}
)
add_library(NovaInfra::Config ALIAS novainfra_config)
target_compile_features(novainfra_config PUBLIC cxx_std_17)
target_include_directories(novainfra_config PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
# toml++ is an implementation detail: compiled into the library, never exported.
target_link_libraries(novainfra_config
    PUBLIC NovaInfra::Core Threads::Threads
    PRIVATE $<BUILD_INTERFACE:novainfra_tomlplusplus>
)
target_compile_definitions(novainfra_config PRIVATE TOML_EXCEPTIONS=0 TOML_HEADER_ONLY=1)

novainfra_configure_library(novainfra_config Config)
novainfra_install_headers()

if(NOVAINFRA_BUILD_TESTS)
    add_subdirectory(tests)
endif()

if(NOVAINFRA_CONFIG_BUILD_EXAMPLES)
    foreach(example IN ITEMS config config_watch config_validation)
        add_executable(example_${example} examples/${example}_example.cpp)
        target_link_libraries(example_${example} PRIVATE NovaInfra::Config)
    endforeach()
endif()

if(NOVAINFRA_CONFIG_BUILD_BENCHMARKS)
    add_executable(novainfra_config_benchmarks benchmarks/config_benchmarks.cpp)
    target_link_libraries(novainfra_config_benchmarks PRIVATE NovaInfra::Config)
endif()

if(NOVAINFRA_CONFIG_BUILD_TOOLS)
    add_executable(config_template_generator tools/config_template_generator.cpp)
    target_link_libraries(config_template_generator PRIVATE NovaInfra::Config)

    add_executable(config_validator tools/config_validator.cpp)
    target_link_libraries(config_validator PRIVATE NovaInfra::Config)
endif()
