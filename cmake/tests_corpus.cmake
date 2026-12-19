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
