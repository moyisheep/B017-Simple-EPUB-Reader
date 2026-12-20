# tests_corpus.cmake —— 语料级批量回归（SIMP-21 固化）
#
# epub_corpus_open：把 ESLIB 语料目录整体打开一遍，逐本记录能否打开 / spine 结构 /
# 失败码与阶段，产出 CSV 供容器层改动前后对比。只链接 core（无 wx / 无渲染）。
#
# 语料目录在工作区外，因此**本目标默认不参与常规 ctest 流程**：
#   - 由 CMake 选项 SR_ENABLE_CORPUS_TESTS 开启目标（默认 OFF，避免每次构建都带上）；
#   - 用例运行期从 --corpus <dir> 或环境变量 SR_CORPUS_DIR 取语料；两者都没有时
#     程序返回 2，ctest 侧以 SKIP_RETURN_CODE 2 记为 SKIP 而不是失败。
# 手动跑（推荐）：
#   build/Release/epub_corpus_open --corpus <语料目录> --csv <输出.csv> --timeout 60
# 一本书一子进程，单本超时（默认 60s）/ 崩溃被逐本隔离并记 TIMEOUT/CRASH。
add_executable(epub_corpus_open
    tests/unit/test_epub_corpus_open.cpp
)
target_link_libraries(epub_corpus_open PRIVATE core)
target_compile_features(epub_corpus_open PRIVATE cxx_std_17)
target_include_directories(epub_corpus_open PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
)
add_test(NAME epub_corpus_open COMMAND epub_corpus_open)
set_tests_properties(epub_corpus_open PROPERTIES SKIP_RETURN_CODE 2)

# SIMP-26：内存预算实测取证（RSS 基线/峰值、连读十本、跳读命中率）。
# 同样是语料级工具，默认不参与常规 ctest；手动：
#   memory_bench --scenario single|ten|scroll --corpus <语料目录>
add_executable(memory_bench tests/unit/test_memory_bench.cpp)
target_link_libraries(memory_bench PRIVATE core)
target_compile_features(memory_bench PRIVATE cxx_std_17)
target_include_directories(memory_bench PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform
)
add_test(NAME memory_bench COMMAND memory_bench --scenario single)
set_tests_properties(memory_bench PROPERTIES SKIP_RETURN_CODE 2)

# SIMP-26：解码图缓存按字节上界的取证探针（直接驱动 IRenderTarget::get_image，
# 注入内存里现生成的大图；改前/改后用 SR_MEM_BUDGET_MB=0 对照）。
#   image_cache_probe [N] [width] [height]      默认 8 张 2000×3000（每张 24MB RGBA）
add_executable(image_cache_probe tests/unit/test_image_cache_probe.cpp)
target_link_libraries(image_cache_probe PRIVATE core render)
target_compile_features(image_cache_probe PRIVATE cxx_std_17)
target_include_directories(image_cache_probe PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform
)
add_test(NAME image_cache_probe COMMAND image_cache_probe 8 2000 3000)
