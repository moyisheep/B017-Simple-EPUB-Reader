# tests_fuzz.cmake —— G13 大文件端到端 + 畸形声明/资源放大 fuzz 测试（由 tests.cmake include）。
# 仅链接 core（book/ 解析器域 + 平台/第三方），不依赖 render/ 与 wx；中性目标可进 ASan 树。
# 样本目录：argv[1]=SR_TESTDATA_DIR（真实样本），argv[2]=构建树内生成样本目录（不入 git）。

# ---- 大文件端到端：程序化生成 ≥40MB TXT / 数十 MB EPUB/CBZ + data/ 最大真实样本 ----
add_executable(test_largefile_e2e tests/unit/test_largefile_e2e.cpp)
target_link_libraries(test_largefile_e2e PRIVATE core)
target_compile_features(test_largefile_e2e PRIVATE cxx_std_17)
target_include_directories(test_largefile_e2e PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Tests)
add_test(NAME largefile_e2e COMMAND test_largefile_e2e
         ${SR_TESTDATA_DIR} ${CMAKE_BINARY_DIR}/large_samples)

# ---- 畸形声明 / 压缩比炸弹 / 长度域不符 / 悬空引用 fuzz ----
add_executable(test_fuzz_parsers tests/unit/test_fuzz_parsers.cpp)
target_link_libraries(test_fuzz_parsers PRIVATE core)
target_compile_features(test_fuzz_parsers PRIVATE cxx_std_17)
target_include_directories(test_fuzz_parsers PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Tests)
add_test(NAME fuzz_parsers COMMAND test_fuzz_parsers
         ${SR_TESTDATA_DIR} ${CMAKE_BINARY_DIR}/fuzz-gen)

# ---- Windows 运行期依赖：三方 DLL + pdfium.dll（LoadLibraryW 加载）----
# 独立 ASan 树不经过 app_wx 的闭包部署，缺这步测试起不来。部署逻辑见 cmake/asan.cmake，
# 与 tests_parsers_core.cmake 共用同一份（此前本文件内联一份，ASan 树上别的目标漏拷）。
if(WIN32)
    sr_test_deploy_runtime(test_largefile_e2e)
    sr_test_deploy_runtime(test_fuzz_parsers)
endif()

# ---- ASan 独立树（SR_ENABLE_ASAN=ON）：补调试信息 + 部署 MSVC ASan 动态运行时 ----
if(SR_ENABLE_ASAN AND WIN32)
    foreach(_sr_fuzz_t IN ITEMS test_largefile_e2e test_fuzz_parsers)
        target_compile_options(${_sr_fuzz_t} PRIVATE /Zi)
        target_link_options(${_sr_fuzz_t} PRIVATE /DEBUG)
    endforeach()
endif()
# ASan 树里这两个目标同样打 sanitizer 标签与选项（部署已在上面完成）
if(SR_ENABLE_ASAN)
    sr_register_sanitizer_tests(largefile_e2e fuzz_parsers)
endif()
