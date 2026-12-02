# tests.cmake —— 测试注册总入口（由顶层 CMakeLists.txt include）
# 分域文件：parsers / djvu / render / host；后续并行任务各自只改自己的分域文件。
enable_testing()

# 测试样本目录：重组后 testdata/ 与 SimpleReader/ 同级（仓库根 testdata/）。
# app 本体 configure/build 不依赖该目录；仅 CTest 运行期定位样本。
# 可用 -DSR_TESTDATA_DIR=<path> 覆盖（例如把 testdata 放到别处）。
set(SR_TESTDATA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../testdata" CACHE PATH "CTest 测试样本目录（app 同级 testdata）")
message(STATUS "SimpleReader testdata dir (SR_TESTDATA_DIR): ${SR_TESTDATA_DIR}")

# SIMPLEADER_CORE_TESTS_ONLY=ON：仅注册 core 中性测试（ASan 独立树用），
# 跳过 render/host/features 等依赖 skia/wx/recorder/qjs 的重目标。
option(SIMPLEADER_CORE_TESTS_ONLY "仅注册 core 中性测试目标（ASan 树）" OFF)

if(SIMPLEADER_CORE_TESTS_ONLY)
    include(${CMAKE_CURRENT_LIST_DIR}/tests_fuzz.cmake)
else()
    include(${CMAKE_CURRENT_LIST_DIR}/tests_parsers.cmake)
    include(${CMAKE_CURRENT_LIST_DIR}/tests_djvu.cmake)
    include(${CMAKE_CURRENT_LIST_DIR}/tests_render.cmake)
    include(${CMAKE_CURRENT_LIST_DIR}/tests_host.cmake)
    include(${CMAKE_CURRENT_LIST_DIR}/tests_features.cmake)
    include(${CMAKE_CURRENT_LIST_DIR}/tests_fuzz.cmake)
endif()