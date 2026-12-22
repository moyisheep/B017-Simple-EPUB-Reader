# 由 2026-11-30 结构重组从原单文件 CMakeLists.txt 机械拆分（行为等价，目标名不变）。
# 2026-12-01 src 源码结构重组：源集路径随职责分域更新（见 docs/src-layout-2026-11-30.md）。

# tests_parsers.cmake —— 解析器 / 格式 / 安全 / 转换域测试（由 tests.cmake include）
# 后续并行任务只改本文件即可，避免与其他分域文件冲突。

# KaTeX 批：MathML → TeX 最小子集转换器回归（纯标准库，无外部依赖）。
add_executable(test_mathml_to_tex
    tests/unit/test_mathml_to_tex.cpp
    src/Engine/MathMlToTex.cpp
)
target_include_directories(test_mathml_to_tex PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
)
target_compile_features(test_mathml_to_tex PRIVATE cxx_std_17)
add_test(NAME mathml_to_tex COMMAND test_mathml_to_tex)

# A5-4：EPUB 字体混淆（IDPF/Adobe）XOR 解密回归（头文件纯算法，无外部依赖）。
add_executable(test_font_obfuscation
    tests/unit/test_font_obfuscation.cpp
)
target_include_directories(test_font_obfuscation PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
)
target_compile_features(test_font_obfuscation PRIVATE cxx_std_17)
add_test(NAME font_obfuscation COMMAND test_font_obfuscation)

# 容器字体解码：woff/woff2 → sfnt（FreeType 表重建；样本 data/tests/katex/fonts）。
add_executable(test_font_decode
    tests/unit/test_font_decode.cpp
    src/Engine/FontDecode.cpp
)
target_include_directories(test_font_decode PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
)
target_link_libraries(test_font_decode PRIVATE Freetype::Freetype)
target_compile_definitions(test_font_decode PRIVATE
    SR_FONT_TESTDATA_DIR="${SR_TESTDATA_DIR}"
)
target_compile_features(test_font_decode PRIVATE cxx_std_17)
add_test(NAME font_decode COMMAND test_font_decode)

# 语言包字形守护（2026-12-22 用户实测「全书：□0.0%」）：值里出现控制字符（如 CR）或
# 任一码点在 UI 字体 cmap 里没有字形即失败。背景见 tests/unit/test_lang_glyphs.cpp 抬头。
add_executable(test_lang_glyphs tests/unit/test_lang_glyphs.cpp)
target_link_libraries(test_lang_glyphs PRIVATE Freetype::Freetype)
target_compile_features(test_lang_glyphs PRIVATE cxx_std_17)
add_test(NAME lang_glyphs COMMAND test_lang_glyphs ${CMAKE_CURRENT_SOURCE_DIR}/assets/lang)

# epub:type 脚注纯函数回归（token 匹配 / 同章片段解析；litehtml 序列化由冒烟覆盖）。
add_executable(test_footnote_notes tests/unit/test_footnote_notes.cpp)
target_include_directories(test_footnote_notes PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit
    ${STB_INCLUDE_DIR}
)
target_compile_definitions(test_footnote_notes PRIVATE SR_RENDER_BACKEND_SDL=1)
target_link_libraries(test_footnote_notes PRIVATE core render lunasvg::lunasvg)
target_compile_features(test_footnote_notes PRIVATE cxx_std_17)
add_test(NAME footnote_notes COMMAND test_footnote_notes)

# SIMP-9：正文链接返回栈（纯模型头文件，无外部依赖；LIFO/去重/深度上限/空栈边界）。
add_executable(test_nav_history tests/unit/test_nav_history.cpp)
target_include_directories(test_nav_history PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/Core)
target_compile_features(test_nav_history PRIVATE cxx_std_17)
add_test(NAME nav_history COMMAND test_nav_history)

# A5-5：video/audio/iframe 降级占位回归（头文件纯算法，无外部依赖）。
add_executable(test_media_fallback
    tests/unit/test_media_fallback.cpp
)
target_include_directories(test_media_fallback PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
)
target_compile_features(test_media_fallback PRIVATE cxx_std_17)
add_test(NAME media_fallback COMMAND test_media_fallback)

if(WIN32)
add_executable(test_hardening tests/unit/test_hardening.cpp)
target_include_directories(test_hardening PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/Book)
target_compile_features(test_hardening PRIVATE cxx_std_17)
add_test(NAME hardening COMMAND test_hardening)
# hardcode-fix：utf8_clip 断言引用 plat::utf8_to_utf16（platform 层函数），需链接 platform。
target_link_libraries(test_hardening PRIVATE platform)

# DebtS2 语料复验驱动（非 CTest 目标；手动 `debt_s2_probe <data_dir> <out>` 跑证据）
add_executable(debt_s2_probe tests/unit/debt_s2_probe.cpp)
target_include_directories(debt_s2_probe PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/Book)
target_link_libraries(debt_s2_probe PRIVATE core)
target_compile_features(debt_s2_probe PRIVATE cxx_std_17)

# ---------------------------------------------------------------------------
# 多格式书籍 + 渲染集成回归：fixture 驱动（sample.txt/html/mobi/chm/cbr/djvu/pdf，
# 目录由 argv[1] / SR_TEST_FIXTURES 指定，默认 <temp>/sr_test_fixtures）。
# fixture 缺失的分区打印 [SKIP] 跳过，存在的分区照常断言；产物在 test-output/。
# 2026-12-01 SoftwareBackend 退役（baeef75）后统一 Skia 后端：镜像 tests_render.cmake
# 的 test_headless_render 接线——编译 skia_backend/skia_metrics/math_raster_skia，
# 定义 SR_RENDER_BACKEND_SDL=1，链接 render（传递 skia 头包含路径）。
# test_formats_and_render.cpp 本身无 software 符号（仅调用 headless_renderer 的
# render_html_to_ppm/png 与 theme/book 接口），无需改测试主体。
# ---------------------------------------------------------------------------
add_executable(test_formats_and_render
    tests/unit/test_formats_and_render.cpp
    src/Core/Theme.cpp
)
target_include_directories(test_formats_and_render PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App          # app_settings.h
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Core        # theme.h
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Core        # lang.h
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform     # platform.h（test 引用的跨平台工具头）
    ${STB_INCLUDE_DIR}
)
target_compile_definitions(test_formats_and_render PRIVATE SR_RENDER_BACKEND_SDL=1)
target_link_libraries(test_formats_and_render PRIVATE core render)
target_compile_features(test_formats_and_render PRIVATE cxx_std_17)
add_test(NAME formats_and_render COMMAND test_formats_and_render
         ${SR_TESTDATA_DIR}/fixtures)
endif()

# ============================================================================
# 2026-12-01 解析域测试补齐（T1/T2/T3/T4/T5/T7 + 范围一安全回归）
# 仅链接 core（book/ 全部解析器 + 平台/第三方），不依赖 render/ 与 wx。
# 2026-12-19 清单与注册循环移入 tests_parsers_core.cmake，与 ASan 独立树共用。
# ============================================================================
include(${CMAKE_CURRENT_LIST_DIR}/tests_parsers_core.cmake)

# 诊断工具（非 CTest）：三格式（MOBI/EPUB/DjVu）目录结构核查 + load 耗时。
# 手动：test_toc_scan <dir> [--verbose]（SR_TOC_FILTER / SR_TOC_REPEAT 可选）。
add_executable(test_toc_scan tests/unit/test_toc_scan.cpp)
target_link_libraries(test_toc_scan PRIVATE core)
target_compile_features(test_toc_scan PRIVATE cxx_std_17)
target_include_directories(test_toc_scan PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/Book)
