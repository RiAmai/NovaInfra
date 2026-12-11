add_executable(novainfra_thread_pool_tests thread_pool_tests.cpp)
target_link_libraries(novainfra_thread_pool_tests PRIVATE NovaInfra::ThreadPool GTest::gtest_main)
target_compile_definitions(novainfra_thread_pool_tests PRIVATE NOVAINFRA_THREAD_POOL_TESTING)
gtest_discover_tests(novainfra_thread_pool_tests DISCOVERY_MODE PRE_TEST)

# Task binding contract: valid uses compile and run...
add_executable(novainfra_thread_pool_task_binding_compile_test task_binding_compile_test.cpp)
target_link_libraries(novainfra_thread_pool_task_binding_compile_test PRIVATE NovaInfra::ThreadPool)
add_test(NAME ThreadPoolCompile.TaskBindingAcceptsCopiesAndExplicitRefs
    COMMAND novainfra_thread_pool_task_binding_compile_test)

# ...and binding an lvalue to a non-const reference parameter is rejected with
# the readable static_assert instead of compiling against a temporary copy.
add_library(novainfra_thread_pool_task_binding_compile_fail OBJECT EXCLUDE_FROM_ALL task_binding_compile_test.cpp)
target_link_libraries(novainfra_thread_pool_task_binding_compile_fail PRIVATE NovaInfra::ThreadPool)
target_compile_definitions(novainfra_thread_pool_task_binding_compile_fail PRIVATE NOVAINFRA_EXPECT_COMPILE_ERROR)
add_test(NAME ThreadPoolCompile.TaskBindingRejectsLvalueForNonConstRef
    COMMAND "${CMAKE_COMMAND}" --build "${CMAKE_BINARY_DIR}" --target novainfra_thread_pool_task_binding_compile_fail
)
set_tests_properties(ThreadPoolCompile.TaskBindingRejectsLvalueForNonConstRef PROPERTIES
    PASS_REGULAR_EXPRESSION "ThreadPool copies the callable and its arguments like std::thread"
)
