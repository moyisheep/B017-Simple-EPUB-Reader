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

# epub:type 脚注纯函数回归（token 匹配 / 同章片段解析；litehtml 序列化由冒烟覆盖）。
add_executable(test_footnote_notes tests/unit/test_footnote_notes.cpp)
target_link_libraries(test_footnote_notes PRIVATE core)
target_compile_features(test_footnote_notes PRIVATE cxx_std_17)
add_test(NAME footnote_notes COMMAND test_footnote_notes)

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
# 定义 SR_RENDER_BACKEND_SKIA=1，链接 unofficial::skia::skia（传递 skia 头包含路径）。
# test_formats_and_render.cpp 本身无 software 符号（仅调用 headless_renderer 的
# render_html_to_ppm/png 与 theme/book 接口），无需改测试主体。
# ---------------------------------------------------------------------------
add_executable(test_formats_and_render
    tests/unit/test_formats_and_render.cpp
    src/Render/SkiaBackend.cpp
    src/Render/SkiaMetrics.cpp
    src/Render/HeadlessRenderer.cpp
    src/Core/Theme.cpp
    src/Engine/MathLayout.cpp
    src/Engine/MathRasterSkia.cpp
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
target_compile_definitions(test_formats_and_render PRIVATE SR_RENDER_BACKEND_SKIA=1)
target_link_libraries(test_formats_and_render PRIVATE core unofficial::skia::skia)
target_compile_features(test_formats_and_render PRIVATE cxx_std_17)
add_test(NAME formats_and_render COMMAND test_formats_and_render
         ${SR_TESTDATA_DIR}/fixtures)
endif()

# ============================================================================
# 2026-12-01 解析域测试补齐（T1/T2/T3/T4/T5/T7 + 范围一安全回归）
# 仅链接 core（book/ 全部解析器 + 平台/第三方），不依赖 render/ 与 wx，
# 在 skia / software 任一后端下均可构建。样本目录经 argv[1] 传入（绝对路径）；
# 生成畸形样本的产物目录经 argv[2] 传入（构建树内 testdata-gen，不入 git）。
# ============================================================================
set(SR_PARSER_TESTS
    test_parser_fuzz        # T1 畸形输入 fuzz harness（确定性样本 + 种子随机变异）
    test_rar_unpack         # T2 RarUnpack 独立单测（含 F4 距离回绕回归）
    test_parser_security    # F6 就地转义 / F8 URL 解码 / HtmlBook 互斥 / TXT 按需
    test_mobi               # T3 MOBI/AZW/AZW3 独立 CTest
    test_chm                # T4 CHM 链路
    test_epub_boundary      # T5 EPUB 边界 + F5 累计闸门/大文件口径
    test_pdf                # T7 PDF 链路（pdfium 动态加载，缺失则 SKIP）
    test_pdf_stream         # G2 PDF 句柄流式内存有界 + 畸形拒绝
    test_container_stream   # G3 MOBI/CHM/CBR/CBZ/EPUB 句柄流式内存有界 + 畸形拒绝
    test_mobi_css           # D4 MOBI 正文 CSS 残留 + flow(CSS/字体) 提取链路回归
    test_epub_toc           # D6 EPUB 目录/spine/正文/CSS 取证探针
    test_book_errors        # B6 加载错误分类（损坏/缺失/DRM → LoadErrorKind）
)
foreach(_t IN LISTS SR_PARSER_TESTS)
    add_executable(${_t} tests/unit/${_t}.cpp)
    target_link_libraries(${_t} PRIVATE core)
    target_compile_features(${_t} PRIVATE cxx_std_17)
    target_include_directories(${_t} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit)
    add_test(NAME ${_t} COMMAND ${_t} ${SR_TESTDATA_DIR} ${CMAKE_BINARY_DIR}/testdata-gen)
endforeach()

# 诊断工具（非 CTest）：三格式（MOBI/EPUB/DjVu）目录结构核查 + load 耗时。
# 手动：test_toc_scan <dir> [--verbose]（SR_TOC_FILTER / SR_TOC_REPEAT 可选）。
add_executable(test_toc_scan tests/unit/test_toc_scan.cpp)
target_link_libraries(test_toc_scan PRIVATE core)
target_compile_features(test_toc_scan PRIVATE cxx_std_17)
target_include_directories(test_toc_scan PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/Book)
