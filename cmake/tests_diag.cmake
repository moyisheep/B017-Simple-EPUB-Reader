# tests_diag.cmake —— 诊断通道（SIMP-31）测试注册。
# 注册表是纯标准库实现，通道传输只在 Windows 上有真实实现；测试目标不依赖 wx/渲染栈。
add_executable(test_diag_registry
    tests/unit/test_diag_registry.cpp
    src/Platform/DiagChannel.cpp)
target_include_directories(test_diag_registry PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform)
# 通道源码整段由该宏裁掉（生产构建不留入口），测试目标显式打开。
target_compile_definitions(test_diag_registry PRIVATE SR_ENABLE_TEST_HOOKS=1)
target_compile_features(test_diag_registry PRIVATE cxx_std_17)
add_test(NAME diag_registry COMMAND test_diag_registry)
