add_executable(novainfra_config_tests config_tests.cpp)
target_link_libraries(novainfra_config_tests PRIVATE NovaInfra::Config GTest::gtest_main)
gtest_discover_tests(novainfra_config_tests DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 30)

foreach(CONFIG_HEADER IN ITEMS novainfra/config/config.h novainfra/config/config_manager.h novainfra/config/error.h novainfra/config/schema.h novainfra/config/snapshot.h novainfra/config/types.h novainfra/config/value.h)
    string(REPLACE "/" "_" CONFIG_HEADER_TARGET "${CONFIG_HEADER}")
    string(REPLACE "." "_" CONFIG_HEADER_TARGET "${CONFIG_HEADER_TARGET}")
    set(CONFIG_HEADER_SOURCE "${CMAKE_CURRENT_BINARY_DIR}/header_compile/${CONFIG_HEADER_TARGET}.cpp")
    file(GENERATE OUTPUT "${CONFIG_HEADER_SOURCE}"
        CONTENT "#include <${CONFIG_HEADER}>\nint main() { return 0; }\n")
    add_executable(novainfra_config_header_${CONFIG_HEADER_TARGET} "${CONFIG_HEADER_SOURCE}")
    target_link_libraries(novainfra_config_header_${CONFIG_HEADER_TARGET} PRIVATE NovaInfra::Config)
    add_test(NAME "ConfigHeader.${CONFIG_HEADER}" COMMAND novainfra_config_header_${CONFIG_HEADER_TARGET})
endforeach()
