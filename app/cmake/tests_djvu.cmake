# tests_djvu.cmake —— DjVu 解码专项测试域（由 tests.cmake include）
# 当前无独立 DjVu CTest 目标（多格式集成回归见 tests_parsers.cmake 的 test_formats_and_render）。
# 后续 DjVu 专项回归（BZZ 逆块 / IW44 / JB2 等）在此文件新增 add_executable + add_test，
# 不要改动其他分域文件，避免并行任务冲突。