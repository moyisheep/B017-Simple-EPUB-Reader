# tests_djvu.cmake —— DjVu 解码专项测试域（由 tests.cmake include）
# 本文件由 F4（DjVu JB2/IW44 扫描页解码 + T6 测试补齐）独占维护；
# 其他分域（parsers/render/host）并行任务不要改动本文件。
#
# test_djvu_decode：
#   1) 解码器畸形输入健壮性（BZZ/JB2/MMR/IW44/compose/PNG），无样本也运行；
#   2) 真实扫描样本端到端（加载/spine/代表页像素统计/关键区域非空/PNG 导出）；
#   3) 截断与坏块端到端不崩溃；
#   4) 惰性解码 + LRU 有界缓存的重复命中与连续翻页。
# 样本缺失时样本相关分区打印 [SKIP] 并返回 0（与其他 CTest 一致）。

add_executable(test_djvu_decode
    tests/unit/test_djvu_decode.cpp
)
target_include_directories(test_djvu_decode PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${STB_INCLUDE_DIR}
)
target_link_libraries(test_djvu_decode PRIVATE core)
if(WIN32)
    # 按需随机读的判据要读常驻集（GetProcessMemoryInfo）
    target_link_libraries(test_djvu_decode PRIVATE psapi)
endif()
target_compile_features(test_djvu_decode PRIVATE cxx_std_17)

# 编译期注入绝对路径：CTest 工作目录为构建树，样本与导出目录均不依赖 cwd。
# 运行期仍可用 argv[1]/argv[2] 或 SR_TESTDATA_DIR/SR_TEST_OUT 覆盖（见测试 main）。
target_compile_definitions(test_djvu_decode PRIVATE
    SR_DJVU_TESTDATA_DIR="${SR_TESTDATA_DIR}"
    SR_DJVU_TEST_OUT_DIR="${CMAKE_BINARY_DIR}/djvu_test_out"
)

add_test(NAME djvu_decode COMMAND test_djvu_decode)
