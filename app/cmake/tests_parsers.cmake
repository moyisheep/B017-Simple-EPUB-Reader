# 由 2026-11-30 结构重组从原单文件 app/CMakeLists.txt 机械拆分（行为等价，目标名不变）。
# 2026-12-01 src 源码结构重组：源集路径随职责分域更新（见 docs/src-layout-2026-11-30.md）。

# tests_parsers.cmake —— 解析器 / 格式 / 安全 / 转换域测试（由 tests.cmake include）
# 后续并行任务只改本文件即可，避免与其他分域文件冲突。

# KaTeX 批：MathML → TeX 最小子集转换器回归（纯标准库，无外部依赖）。
add_executable(test_mathml_to_tex
    src/tests/test_mathml_to_tex.cpp
    src/math/mathml_to_tex.cpp
)
target_include_directories(test_mathml_to_tex PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/math
)
target_compile_features(test_mathml_to_tex PRIVATE cxx_std_20)
add_test(NAME mathml_to_tex COMMAND test_mathml_to_tex)

# A5-4：EPUB 字体混淆（IDPF/Adobe）XOR 解密回归（头文件纯算法，无外部依赖）。
add_executable(test_font_obfuscation
    src/tests/test_font_obfuscation.cpp
)
target_include_directories(test_font_obfuscation PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/book
)
target_compile_features(test_font_obfuscation PRIVATE cxx_std_20)
add_test(NAME font_obfuscation COMMAND test_font_obfuscation)

# A5-5：video/audio/iframe 降级占位回归（头文件纯算法，无外部依赖）。
add_executable(test_media_fallback
    src/tests/test_media_fallback.cpp
)
target_include_directories(test_media_fallback PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/book
)
target_compile_features(test_media_fallback PRIVATE cxx_std_20)
add_test(NAME media_fallback COMMAND test_media_fallback)

if(WIN32)
add_executable(test_hardening src/tests/test_hardening.cpp)
target_include_directories(test_hardening PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/book)
target_compile_features(test_hardening PRIVATE cxx_std_20)
add_test(NAME hardening COMMAND test_hardening)

# DebtS2 语料复验驱动（非 CTest 目标；手动 `debt_s2_probe <testdata> <out>` 跑证据）
add_executable(debt_s2_probe src/tests/debt_s2_probe.cpp)
target_include_directories(debt_s2_probe PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/book)
target_link_libraries(debt_s2_probe PRIVATE core)
target_compile_features(debt_s2_probe PRIVATE cxx_std_20)

# ---------------------------------------------------------------------------
# 多格式书籍 + 渲染集成回归：fixture 驱动（sample.txt/html/mobi/chm/cbr/djvu/pdf，
# 目录由 argv[1] / SR_TEST_FIXTURES 指定，默认 <temp>/sr_test_fixtures）。
# fixture 缺失的分区打印 [SKIP] 跳过，存在的分区照常断言；产物在 test-output/。
# ---------------------------------------------------------------------------
add_executable(test_formats_and_render
    src/tests/test_formats_and_render.cpp
    src/render/software_backend.cpp
    src/render/headless_renderer.cpp
    src/theme/theme.cpp
    src/math/math_layout.cpp
)
target_include_directories(test_formats_and_render PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/app          # app_settings.h
    ${CMAKE_CURRENT_SOURCE_DIR}/src/theme        # theme.h
    ${CMAKE_CURRENT_SOURCE_DIR}/src/i18n        # lang.h
    ${CMAKE_CURRENT_SOURCE_DIR}/src/math
    ${CMAKE_CURRENT_SOURCE_DIR}/src/platform     # platform.h（test 引用的跨平台工具头）
    ${STB_INCLUDE_DIR}
)
target_link_libraries(test_formats_and_render PRIVATE core)
target_compile_features(test_formats_and_render PRIVATE cxx_std_20)
add_test(NAME formats_and_render COMMAND test_formats_and_render
         ${SR_TESTDATA_DIR}/fixtures)
endif()
