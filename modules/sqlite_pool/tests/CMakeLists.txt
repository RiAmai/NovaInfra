if(NOT NOVAINFRA_NO_EXCEPTIONS)

    add_executable(novainfra_sqlite_pool_tests sqlite_pool_tests.cpp)
    target_link_libraries(novainfra_sqlite_pool_tests PRIVATE NovaInfra::SqlitePool GTest::gtest_main)
    gtest_discover_tests(novainfra_sqlite_pool_tests DISCOVERY_MODE PRE_TEST)
endif()

foreach(SQLITE_POOL_HEADER IN ITEMS novainfra/sqlite_pool/connection_pool.h novainfra/sqlite_pool/read_conn.h novainfra/sqlite_pool/write_conn.h novainfra/sqlite_pool/statement.h novainfra/sqlite_pool/sqlite_error.h novainfra/sqlite_pool/types.h novainfra/sqlite_pool/transaction.h)
    string(REPLACE "/" "_" SQLITE_POOL_HEADER_TARGET "${SQLITE_POOL_HEADER}")
    string(REPLACE "." "_" SQLITE_POOL_HEADER_TARGET "${SQLITE_POOL_HEADER_TARGET}")
    set(SQLITE_POOL_HEADER_SOURCE "${CMAKE_CURRENT_BINARY_DIR}/header_compile/${SQLITE_POOL_HEADER_TARGET}.cpp")
    file(GENERATE OUTPUT "${SQLITE_POOL_HEADER_SOURCE}"
        CONTENT "#include <${SQLITE_POOL_HEADER}>\nint main() { return 0; }\n")
    add_executable(novainfra_sqlite_pool_header_${SQLITE_POOL_HEADER_TARGET} "${SQLITE_POOL_HEADER_SOURCE}")
    target_link_libraries(novainfra_sqlite_pool_header_${SQLITE_POOL_HEADER_TARGET} PRIVATE NovaInfra::SqlitePool)
    add_test(NAME "SqlitePoolHeader.${SQLITE_POOL_HEADER}" COMMAND novainfra_sqlite_pool_header_${SQLITE_POOL_HEADER_TARGET})
endforeach()
