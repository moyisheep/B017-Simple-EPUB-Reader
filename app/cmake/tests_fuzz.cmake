# tests_fuzz.cmake —— G13 大文件端到端 + 畸形声明/资源放大 fuzz 测试（由 tests.cmake include）。
# 仅链接 core（book/ 解析器域 + 平台/第三方），不依赖 render/ 与 wx；中性目标可进 ASan 树。
# 样本目录：argv[1]=SR_TESTDATA_DIR（真实样本），argv[2]=构建树内生成样本目录（不入 git）。

# ---- 大文件端到端：程序化生成 ≥40MB TXT / 数十 MB EPUB/CBZ + testdata 最大真实样本 ----
add_executable(test_largefile_e2e src/tests/test_largefile_e2e.cpp)
target_link_libraries(test_largefile_e2e PRIVATE core)
target_compile_features(test_largefile_e2e PRIVATE cxx_std_20)
target_include_directories(test_largefile_e2e PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tests)
add_test(NAME largefile_e2e COMMAND test_largefile_e2e
         ${SR_TESTDATA_DIR} ${CMAKE_BINARY_DIR}/large_samples)

# ---- 畸形声明 / 压缩比炸弹 / 长度域不符 / 悬空引用 fuzz ----
add_executable(test_fuzz_parsers src/tests/test_fuzz_parsers.cpp)
target_link_libraries(test_fuzz_parsers PRIVATE core)
target_compile_features(test_fuzz_parsers PRIVATE cxx_std_20)
target_include_directories(test_fuzz_parsers PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/tests)
add_test(NAME fuzz_parsers COMMAND test_fuzz_parsers
         ${SR_TESTDATA_DIR} ${CMAKE_BINARY_DIR}/fuzz-gen)

# ---- ASan 独立树（SR_ENABLE_ASAN=ON）：补调试信息 + 部署 MSVC ASan 动态运行时 ----
option(SR_ENABLE_ASAN "构建 ASan 检测目标（MSVC /fsanitize=address 树用）" OFF)
if(SR_ENABLE_ASAN AND WIN32)
    foreach(_sr_fuzz_t IN ITEMS test_largefile_e2e test_fuzz_parsers)
        target_compile_options(${_sr_fuzz_t} PRIVATE /Zi)
        target_link_options(${_sr_fuzz_t} PRIVATE /DEBUG)
    endforeach()
    file(GLOB _sr_asan_dlls
        "C:/Program Files (x86)/Microsoft Visual Studio/2019/Community/VC/Tools/MSVC/*/bin/Hostx64/x64/clang_rt.asan_dynamic-x86_64.dll")
    # 本机 System32 的 VC 运行时为 14.44，新于本工具集 ASan 14.29 的函数解码器，
    # 直接用系统 CRT 会在启动期触发 "interception failed for a targeted function"。
    # 随 exe 部署同工具集的 vcruntime/msvcp 本地副本（应用目录优先于 System32 检索）。
    file(GLOB _sr_asan_crts
        "C:/Program Files (x86)/Microsoft Visual Studio/2019/Community/VC/Tools/MSVC/*/bin/Hostx64/x64/vcruntime140.dll"
        "C:/Program Files (x86)/Microsoft Visual Studio/2019/Community/VC/Tools/MSVC/*/bin/Hostx64/x64/vcruntime140_1.dll"
        "C:/Program Files (x86)/Microsoft Visual Studio/2019/Community/VC/Tools/MSVC/*/bin/Hostx64/x64/msvcp140.dll"
        "C:/Program Files (x86)/Microsoft Visual Studio/2019/Community/VC/Tools/MSVC/*/bin/Hostx64/x64/msvcp140_1.dll"
        "C:/Program Files (x86)/Microsoft Visual Studio/2019/Community/VC/Tools/MSVC/*/bin/Hostx64/x64/msvcp140_2.dll"
        "C:/Program Files (x86)/Microsoft Visual Studio/2019/Community/VC/Tools/MSVC/*/bin/Hostx64/x64/msvcp140_atomic_wait.dll"
        "C:/Program Files (x86)/Microsoft Visual Studio/2019/Community/VC/Tools/MSVC/*/bin/Hostx64/x64/msvcp140_codecvt_ids.dll")
    foreach(_sr_fuzz_t IN ITEMS test_largefile_e2e test_fuzz_parsers)
        if(_sr_asan_dlls)
            list(GET _sr_asan_dlls 0 _sr_asan_dll)
            add_custom_command(TARGET ${_sr_fuzz_t} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${_sr_asan_dll}"
                    "$<TARGET_FILE_DIR:${_sr_fuzz_t}>")
        endif()
        foreach(_sr_crt IN LISTS _sr_asan_crts)
            add_custom_command(TARGET ${_sr_fuzz_t} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${_sr_crt}"
                    "$<TARGET_FILE_DIR:${_sr_fuzz_t}>")
        endforeach()
    endforeach()
endif()

# Windows：core 传递的共享库 DLL 与运行期 LoadLibrary 的 pdfium.dll 显式拷到 exe 目录。
# 独立 ASan 树不经过 app_wx 的闭包部署，这里按导入目标精确拷贝（对齐 tests_host.cmake 口径）。
if(WIN32)
    foreach(_sr_fuzz_t IN ITEMS test_largefile_e2e test_fuzz_parsers)
        foreach(_sr_fuzz_dep miniz::miniz tinyxml2::tinyxml2 lunasvg::lunasvg
                              BLAKE3::blake3 libcmark-gfm libcmark-gfm-extensions
                              unofficial::sqlite3::sqlite3)
            if(TARGET ${_sr_fuzz_dep})
                add_custom_command(TARGET ${_sr_fuzz_t} POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "$<TARGET_FILE:${_sr_fuzz_dep}>"
                        "$<TARGET_FILE_DIR:${_sr_fuzz_t}>")
            endif()
        endforeach()
        add_custom_command(TARGET ${_sr_fuzz_t} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_SOURCE_DIR}/third_party/pdfium/pdfium.dll"
                "$<TARGET_FILE_DIR:${_sr_fuzz_t}>")
    endforeach()
endif()
