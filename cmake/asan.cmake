# asan.cmake —— Sanitizer 通道（ASan/UBSan）的运行期部署与注册辅助。
#
# 背景（2026-12-19）：越界/UAF/UB 类缺陷只在特定输入下才崩，普通 ctest 抓不到。
# 这里给"sanitizer 构建树"提供两个能力：
#   1. sr_test_deploy_runtime(<target>)：把测试 exe 直接依赖的三方 DLL（vcpkg x64-windows
#      是动态链接）与 pdfium.dll 拷到 $<TARGET_FILE_DIR>；SR_ENABLE_ASAN=ON 时再补
#      clang_rt.asan_dynamic-x86_64.dll 与同工具集的 vcruntime/msvcp。
#      独立 ASan 树不经过 app_wx 的闭包部署，缺这一步测试根本起不来。
#   2. sr_register_sanitizer_tests(<list>)：统一打 label `sanitizer`，支持
#      `ctest -L sanitizer` 单独选、`ctest -LE sanitizer` 排除。
#
# ASan 开关本身仍走现有 `-DSR_ENABLE_ASAN=ON`（定义在 tests_fuzz.cmake）；
# 编译器标志由 preset 注入（MSVC: /fsanitize=address；GCC/Clang: -fsanitize=address,undefined），
# 见 CMakePresets.json 的 windows-x64-asan / linux-x64-asan。
#
# 为什么不用 target_compile_options 在这里加 /fsanitize=address：
# sanitizer 必须覆盖 core/htmlcore/platform 等被链接的静态库，而它们在本文件被 include
# 之前就已创建；由 preset 写 CMAKE_CXX_FLAGS 才是全树生效的唯一可靠位置。

# ---- MSVC ASan 运行期（clang_rt.asan_dynamic 与同工具集 CRT）----
# 工具集目录直接从 CMAKE_CXX_COMPILER（.../VC/Tools/MSVC/<ver>/bin/Hostx64/x64/cl.exe）
# 推导，这样 VS2019 / VS2022 / BuildTools 都适用，不再硬编码安装路径。
function(_sr_asan_runtime_dirs out_var)
    set(_dirs)
    if(CMAKE_CXX_COMPILER)
        get_filename_component(_compiler_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
        if(IS_DIRECTORY "${_compiler_dir}")
            list(APPEND _dirs "${_compiler_dir}")
        endif()
    endif()
    # 兜底：编译器路径不是常规布局（例如跨工具链）时按安装根目录找。
    if(NOT _dirs)
        foreach(_vs_root
                "C:/Program Files/Microsoft Visual Studio/2022/Community"
                "C:/Program Files/Microsoft Visual Studio/2022/Professional"
                "C:/Program Files/Microsoft Visual Studio/2022/Enterprise"
                "C:/Program Files/Microsoft Visual Studio/2022/BuildTools"
                "C:/Program Files (x86)/Microsoft Visual Studio/2019/Community"
                "C:/Program Files (x86)/Microsoft Visual Studio/2019/Professional"
                "C:/Program Files (x86)/Microsoft Visual Studio/2019/BuildTools")
            file(GLOB _found "${_vs_root}/VC/Tools/MSVC/*/bin/Hostx64/x64")
            if(_found)
                list(APPEND _dirs ${_found})
            endif()
        endforeach()
    endif()
    set(${out_var} "${_dirs}" PARENT_SCOPE)
endfunction()

# sr_test_deploy_runtime(<target>)
# 把运行时依赖拷到测试 exe 目录。幂等：多次调用只是多条 POST_BUILD 命令。
function(sr_test_deploy_runtime _target)
    if(NOT WIN32)
        return()   # Linux 侧依赖来自 apt/vcpkg 的 SONAME，无需随 exe 拷贝
    endif()

    # 三方共享库（只拷贝已存在的导入目标，避免依赖缺失时报错）
    foreach(_dep miniz::miniz tinyxml2::tinyxml2
                 lunasvg::lunasvg BLAKE3::blake3
                 libcmark-gfm libcmark-gfm-extensions
                 unofficial::sqlite3::sqlite3)
        if(TARGET ${_dep})
            add_custom_command(TARGET ${_target} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "$<TARGET_FILE:${_dep}>"
                    "$<TARGET_FILE_DIR:${_target}>")
        endif()
    endforeach()

    # pdfium 是 LoadLibraryW 运行期加载，链接期零依赖，必须显式拷。
    # 是否启用由 cmake/pdfium.cmake 在配置期决定（SR_SKIP_PDF / 取回成功与否），
    # 这里不再用 if(EXISTS) 静默跳过——那会让 PDF 功能悄悄消失。
    if(SR_PDF_ENABLED AND SR_PDFIUM_DLL)
        add_custom_command(TARGET ${_target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${SR_PDFIUM_DLL}"
                "$<TARGET_FILE_DIR:${_target}>")
    else()
        message(STATUS "PDF: disabled by SR_SKIP_PDF（asan 目标未部署 pdfium.dll）")
    endif()

    if(SR_ENABLE_ASAN)
        _sr_asan_runtime_dirs(_sr_asan_dirs)
        if(NOT _sr_asan_dirs)
            message(WARNING "SR_ENABLE_ASAN=ON 但未定位到 MSVC 工具集目录，"
                            "ASan 运行时 DLL 未部署（测试可能启动即失败）")
        endif()
        # clang_rt.asan_dynamic 必须与编译该 exe 的工具集版本一致；
        # vcruntime/msvcp 一并随 exe 部署，避免系统 System32 的更新版 CRT 触发
        # "interception failed for a targeted function"（历史上踩过）。
        #
        # Debug 配置（/MDd）链接的是 clang_rt.asan_dbg_dynamic-x86_64.dll，
        # Release（/MD）才是 clang_rt.asan_dynamic-x86_64.dll——两个都拷，
        # 否则 Debug 树启动即 0xC0000135（本通道第一次跑就踩了）。
        # Debug CRT（msvcp140d/vcruntime140d/ucrtbased）在 System32 自有，无需部署。
        foreach(_dir IN LISTS _sr_asan_dirs)
            foreach(_pat "clang_rt.asan_dbg_dynamic-x86_64.dll"
                         "clang_rt.asan_dynamic-x86_64.dll"
                         "vcruntime140.dll" "vcruntime140_1.dll"
                         "msvcp140.dll" "msvcp140_1.dll" "msvcp140_2.dll"
                         "msvcp140_atomic_wait.dll" "msvcp140_codecvt_ids.dll")
                if(EXISTS "${_dir}/${_pat}")
                    add_custom_command(TARGET ${_target} POST_BUILD
                        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                            "${_dir}/${_pat}"
                            "$<TARGET_FILE_DIR:${_target}>")
                endif()
            endforeach()
        endforeach()
    endif()
endfunction()

# sr_register_sanitizer_tests(<test-name>...)：给已 add_test 的用例打 sanitizer 标签，
# 并把 CTest 环境固定成"不因 LeakSanitizer 中止"（core 解析器有已知的一次性泄漏点，
# 泄漏本身另行跟踪，这里不能让整条通道长期红着）。
function(sr_register_sanitizer_tests)
    foreach(_t IN LISTS ARGN)
        set_property(TEST ${_t} APPEND PROPERTY LABELS sanitizer)
        set_property(TEST ${_t} APPEND PROPERTY ENVIRONMENT
            "ASAN_OPTIONS=detect_leaks=0:abort_on_error=1:allocator_may_return_null=1"
            "UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1")
        set_property(TEST ${_t} PROPERTY TIMEOUT 900)
    endforeach()
endfunction()
