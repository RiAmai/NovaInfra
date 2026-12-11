novainfra_enable_warnings()

# 是否构建状态机示例程序。
option(NOVAINFRA_STATE_MACHINE_BUILD_EXAMPLES "Build state machine examples" ${NOVAINFRA_BUILD_EXAMPLES})

# 状态机核心为 header-only 接口，底层实现和 Runtime 都在头文件中。
# vendored 的 Boost.SML 安装在 <novainfra/third_party/boost/sml.hpp>，不占用 <boost/...>。
add_library(novainfra_state_machine INTERFACE)
add_library(NovaInfra::StateMachine ALIAS novainfra_state_machine)
target_compile_features(novainfra_state_machine INTERFACE cxx_std_17)
target_include_directories(novainfra_state_machine INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_link_libraries(novainfra_state_machine INTERFACE NovaInfra::Core)

novainfra_configure_interface_library(novainfra_state_machine StateMachine)
novainfra_install_headers()

if(NOVAINFRA_BUILD_TESTS)
    add_subdirectory(tests)
endif()

if(NOVAINFRA_STATE_MACHINE_BUILD_EXAMPLES)
    # 示例展示 typed event 和外部 executor 的基本用法。
    add_executable(example_state_machine examples/state_machine_example.cpp)
    target_link_libraries(example_state_machine PRIVATE NovaInfra::StateMachine)

    # 复杂状态机示例：订单处理、门禁系统和游戏角色状态。
    add_executable(example_state_machine_complex examples/complex_example.cpp)
    target_link_libraries(example_state_machine_complex PRIVATE NovaInfra::StateMachine)
endif()
