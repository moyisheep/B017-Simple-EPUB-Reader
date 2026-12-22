# tests.cmake —— 测试注册总入口（由顶层 CMakeLists.txt include）
# 分域文件：parsers / djvu / render / host / features / fuzz；后续并行任务各自只改自己的分域文件。
enable_testing()

# SIMP-21：语料级批量打开回归（epub_corpus_open，只链接 core）。语料目录在工作区外，
# 因此由 SR_ENABLE_CORPUS_TESTS 显式开启；运行期缺语料时该用例返回 2 记 SKIP。
if(SR_ENABLE_CORPUS_TESTS)
    include(${CMAKE_CURRENT_LIST_DIR}/tests_corpus.cmake)
endif()

# 测试样本目录：布局扁平化后位于仓库根 data/。
# app 本体 configure/build 不依赖该目录；仅 CTest 运行期定位样本。
# 可用 -DSR_TESTDATA_DIR=<path> 覆盖（例如把 data/ 放到别处）。
set(SR_TESTDATA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/data" CACHE PATH "CTest 测试样本目录（仓库根 data/）")
message(STATUS "SimpleReader testdata dir (SR_TESTDATA_DIR): ${SR_TESTDATA_DIR}")

# SIMPLEADER_CORE_TESTS_ONLY：仅注册 core 中性测试（ASan 独立树用），
# 跳过 render/host/features 等依赖 SDL 后端/wx/recorder 的重目标。
# 该 option 在顶层 CMakeLists.txt 声明（渲染库的构建也依赖它）。

# sanitizer 通道总开关（2026-12-19 从 tests_fuzz.cmake 提到这里）：
# 编译/链接标志由 preset 注入（MSVC /fsanitize=address；GCC/Clang -fsanitize=address,undefined），
# 本开关只负责"给测试目标补调试信息 + 部署 asan 动态运行时 + 打 sanitizer 标签"。
# 任意分域文件在注册测试时都可直接读它，不必等自己 include 顺序。
option(SR_ENABLE_ASAN "构建 sanitizer 检测树（ASan/UBSan）的测试运行期" OFF)
include(${CMAKE_CURRENT_LIST_DIR}/asan.cmake)

if(SIMPLEADER_CORE_TESTS_ONLY)
    if(SR_ENABLE_ASAN)
        # ASan 树：把纯解析域（只链接 core）的用例全部纳入，默认 ctest 即覆盖
        # 越界/UAF/UB 常见触发面；依赖渲染栈的用例留给常规树。
        include(${CMAKE_CURRENT_LIST_DIR}/tests_parsers_core.cmake)
    endif()
    include(${CMAKE_CURRENT_LIST_DIR}/tests_fuzz.cmake)
else()
    include(${CMAKE_CURRENT_LIST_DIR}/tests_parsers.cmake)
    include(${CMAKE_CURRENT_LIST_DIR}/tests_djvu.cmake)
    include(${CMAKE_CURRENT_LIST_DIR}/tests_render.cmake)
    include(${CMAKE_CURRENT_LIST_DIR}/tests_host.cmake)
    include(${CMAKE_CURRENT_LIST_DIR}/tests_features.cmake)
    include(${CMAKE_CURRENT_LIST_DIR}/tests_diag.cmake)
    include(${CMAKE_CURRENT_LIST_DIR}/tests_fuzz.cmake)
endif()

# 每条测试的临时目录按构建树隔离：TempDir.h 优先读 SR_TEST_TMP_DIR，否则靠 cwd 向上
# 找 .build——两条线同时跑 ctest 会共用同一份 .build/_testtmp/<用例>/ 并互相清目录
# （2026-12-23 实测：集成树的 settings_toml 子进程临时根被另一条线删掉）。这里统一
# 注入本树路径，只有用例自己用 set_tests_properties 显式给 ENVIRONMENT 的那几条
# 不受影响（APPEND 不覆盖既有条目）。
get_property(_sr_all_tests DIRECTORY PROPERTY TESTS)
if(_sr_all_tests)
    set_property(TEST ${_sr_all_tests} APPEND PROPERTY
                 ENVIRONMENT "SR_TEST_TMP_DIR=${CMAKE_BINARY_DIR}/_testtmp")
endif()
