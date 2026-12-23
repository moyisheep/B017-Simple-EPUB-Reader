# 由 2026-11-30 结构重组从原单文件 CMakeLists.txt 机械拆分（行为等价，目标名不变）。
# 2026-12-01 src 源码结构重组：源集路径随职责分域更新（见 docs/src-layout-2026-11-30.md）。

# tests_render.cmake —— 渲染后端 / 排版出图 / 性能探针域测试（由 tests.cmake include）
# 后续并行任务只改本文件即可，避免与其他分域文件冲突。

if(WIN32)
# ---------------------------------------------------------------------------
# 离屏渲染通道回归（2026-11-30 SoftwareBackend 退役后统一 Skia 后端）：
# SkiaBackend + SkiaMetrics + HeadlessRenderer。基础 HTML→PPM/PNG 出图 + 像素断言，
# data/_t3.html 黄金样本（argv[1] 传入），TXTBook 章节与三配色变体。产物保留在
# <cwd>/test-output/（SR_TEST_OUT 可覆盖）。保留独立 CTest 名 headless_render 以维持
# TXTBook 书源离屏渲染覆盖（见 docs/backend-retirement-2026-11-30.md）。
# ---------------------------------------------------------------------------
# ---------------------------------------------------------------------------
# 金样本判据支撑库（SIMP-27）：感知哈希 + 结构指纹的两层判定，纯标准库。
# 参数在 tests/golden/criteria.ini（运行期可用 SR_GOLDEN_CRITERIA 覆盖）；
# 判据实现见 tests/support/golden_diff.h，命令行入口是 tests/tools/golden_diff_main.cpp。
# ---------------------------------------------------------------------------
add_library(golden_support STATIC tests/support/golden_diff.cpp)
target_include_directories(golden_support PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/tests/support)
target_compile_features(golden_support PUBLIC cxx_std_17)
target_compile_definitions(golden_support PUBLIC SR_GOLDEN_CRITERIA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/golden")

add_executable(golden_diff tests/tools/golden_diff_main.cpp)
target_link_libraries(golden_diff PRIVATE golden_support)
target_compile_features(golden_diff PRIVATE cxx_std_17)

# 判据自身的方向性用例（有意改动要过、真回归要红），纯合成样本，无渲染栈依赖。
add_executable(test_golden_diff tests/unit/test_golden_diff.cpp)
target_compile_definitions(test_golden_diff PRIVATE
    SR_GOLDEN_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"   # 产物落 <源码根>/.build/_testtmp/（禁 %TEMP%）
    SR_GOLDEN_CRITERIA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/golden")
target_link_libraries(test_golden_diff PRIVATE golden_support)
target_compile_features(test_golden_diff PRIVATE cxx_std_17)
add_test(NAME golden_diff COMMAND test_golden_diff)

# 版式不变式 golden 的样本页探针（非 CTest）：三页（纯文本/带图/目录），
# --font-px 改字号、--offset-px 挪版心，用来做「同一页重渲必绿 / 改 1px 必红」的反证。
add_executable(golden_pages tests/tools/golden_pages.cpp)
target_include_directories(golden_pages PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
    ${STB_INCLUDE_DIR}
)
target_compile_definitions(golden_pages PRIVATE SR_RENDER_BACKEND_SDL=1)
target_link_libraries(golden_pages PRIVATE core render lunasvg::lunasvg golden_support)
target_compile_features(golden_pages PRIVATE cxx_std_17)

add_executable(test_headless_render
    tests/unit/test_headless_render.cpp
)
target_include_directories(test_headless_render PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
    ${STB_INCLUDE_DIR}                     # skia_backend 的 stb_image(_write)
)
target_compile_definitions(test_headless_render PRIVATE SR_RENDER_BACKEND_SDL=1)
target_link_libraries(test_headless_render PRIVATE core render lunasvg::lunasvg)
target_compile_features(test_headless_render PRIVATE cxx_std_17)
add_test(NAME headless_render COMMAND test_headless_render
         ${SR_TESTDATA_DIR})
target_compile_definitions(test_headless_render PRIVATE SR_TESTDATA_DIR="${SR_TESTDATA_DIR}")
endif()

# ---------------------------------------------------------------------------
# Skia 渲染回归（SoftwareBackend 退役后为唯一渲染回归）：原语直测 + HTML 通道
# （HeadlessRenderer 固定 Skia）+ 平台分目录 golden 基准（--update-golden 刷新）。
# 产物 PNG/PPM 写到 <cwd>/test-output/。
# ---------------------------------------------------------------------------
add_executable(test_skia_render
    tests/unit/test_skia_render.cpp
)
target_include_directories(test_skia_render PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
    ${STB_INCLUDE_DIR}                     # skia_backend 的 stb_image(_write)
)
target_compile_definitions(test_skia_render PRIVATE SR_RENDER_BACKEND_SDL=1)
target_link_libraries(test_skia_render PRIVATE core render lunasvg::lunasvg golden_support)
target_compile_definitions(test_skia_render PRIVATE
    SR_GOLDEN_LAYOUT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/golden/layout")
target_compile_features(test_skia_render PRIVATE cxx_std_17)
add_test(NAME skia_render COMMAND test_skia_render
         ${SR_TESTDATA_DIR})
target_compile_definitions(test_skia_render PRIVATE SR_TESTDATA_DIR="${SR_TESTDATA_DIR}")

# ---------------------------------------------------------------------------
# EPUB 语料批量审计探针（非 CTest）：静态脚本探测/CSS 命中/包内字体登记/排版计时。
# 手动 `epub_audit <语料目录> <输出目录> [--scripts-only] [--limit N] [--chapters N]`。
# ---------------------------------------------------------------------------
add_executable(epub_audit
    tests/integration/epub_audit.cpp
)
target_include_directories(epub_audit PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    ${STB_INCLUDE_DIR}
)
target_compile_definitions(epub_audit PRIVATE SR_RENDER_BACKEND_SDL=1)
target_link_libraries(epub_audit PRIVATE core render platform lunasvg::lunasvg)
target_compile_features(epub_audit PRIVATE cxx_std_17)

# Math 批：自有子集栅格化回归（MathLayout 中性层 + Skia 离屏 PNG）。
add_executable(test_math_raster
    tests/unit/test_math_raster.cpp
)
target_include_directories(test_math_raster PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include/litehtml
    ${STB_INCLUDE_DIR}
)
target_compile_definitions(test_math_raster PRIVATE SR_RENDER_BACKEND_SDL=1 SR_TESTDATA_DIR="${SR_TESTDATA_DIR}")
# 新版 litehtml 把 css_length::val() 从头文件 inline 移到 css_length.cpp，本目标
# 自身只编 SkiaMetrics 而不带 litehtml 源集，需要链接 core 提供该符号。
target_link_libraries(test_math_raster PRIVATE core render platform lunasvg::lunasvg golden_support)
target_compile_definitions(test_math_raster PRIVATE
    SR_GOLDEN_LAYOUT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/golden/layout")
target_compile_features(test_math_raster PRIVATE cxx_std_17)
add_test(NAME math_raster COMMAND test_math_raster)

# 数学字体探针：断言 STIX 族名直通与字形差异。fontconfig 对不存在的族名永不失败、
# 永远返回最佳猜测（= 正文字体），这类静默回退没有报错，只能靠用例守住。
add_executable(test_math_font
    tests/unit/test_math_font.cpp
)
target_include_directories(test_math_font PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include/litehtml
)
target_compile_definitions(test_math_font PRIVATE SR_RENDER_BACKEND_SDL=1 SR_TESTDATA_DIR="${SR_TESTDATA_DIR}")
target_link_libraries(test_math_font PRIVATE core render platform)
target_compile_features(test_math_font PRIVATE cxx_std_17)
add_test(NAME math_font COMMAND test_math_font)

# 用户素材页逐公式回归：pages/ 下四份页面（Mozilla / Browser / W3C 裁剪 / mml: 前缀）+ 行为断言。
add_executable(test_mathml_pages
    tests/unit/test_mathml_pages.cpp
)
target_include_directories(test_mathml_pages PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include/litehtml
    ${STB_INCLUDE_DIR}
)
target_compile_definitions(test_mathml_pages PRIVATE SR_RENDER_BACKEND_SDL=1 SR_TESTDATA_DIR="${SR_TESTDATA_DIR}")
target_link_libraries(test_mathml_pages PRIVATE core render platform lunasvg::lunasvg)
target_compile_features(test_mathml_pages PRIVATE cxx_std_17)
add_test(NAME mathml_pages COMMAND test_mathml_pages)

# 数学字面走 exe_dir/fonts：显式部署，不再依赖「测试 exe 与 app_wx 同目录」蹭到字体
# （只编测试目标时 app_wx 不参与构建，字体就会缺，测出来是静默回退的假绿）。
foreach(_sr_math_test test_math_font test_math_raster test_mathml_pages)
    add_custom_command(TARGET ${_sr_math_test} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
                ${CMAKE_CURRENT_SOURCE_DIR}/data/fonts
                $<TARGET_FILE_DIR:${_sr_math_test}>/fonts
        COMMENT "Deploy STIX math fonts (${_sr_math_test})")
endforeach()

# 原生内联 SVG：SvgCache 解析/尺寸/aspect-fit/currentColor/通道序
# P1 起 SvgCache.cpp 依赖 SdlFont.h（font_library().match_system 解析 CJK 面）：
#   ① 头依赖 → 需要 harfbuzz/freetype/fontconfig 的 include（否则 C1083: hb.h）
#   ② 符号依赖 → SdlFont 的 FontLibrary 构造调用 render::configure_fontconfig，
#      该符号在 RenderBackend.cpp，逐个补库也补不出来
# 所以改为链接 render（其 PUBLIC 已带 platform/Freetype/harfbuzz/Fontconfig），
# 不再自己编 SvgCache.cpp——与 test_math_raster 同一写法。
add_executable(test_svg_cache tests/unit/test_svg_cache.cpp)
target_link_libraries(test_svg_cache PRIVATE render lunasvg::lunasvg)
target_compile_features(test_svg_cache PRIVATE cxx_std_17)
add_test(NAME svg_cache COMMAND test_svg_cache)

# ---------------------------------------------------------------------------
# 章高快照（litehtml 升级的规模看守）：同一批书在换树前后各跑一次，逐章比对高度。
# 不注册为 CTest（要跑全语料、耗时数分钟），由升级流程显式调用：
#   chapter_height_snapshot <data> <out.csv> [width] [max-chapters]
# ---------------------------------------------------------------------------
add_executable(chapter_height_snapshot tests/unit/chapter_height_snapshot.cpp)
target_include_directories(chapter_height_snapshot PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Core
)
target_compile_definitions(chapter_height_snapshot PRIVATE SR_RENDER_BACKEND_SDL=1)
target_link_libraries(chapter_height_snapshot PRIVATE core render lunasvg::lunasvg)
target_compile_features(chapter_height_snapshot PRIVATE cxx_std_17)

# ---------------------------------------------------------------------------
# P2 性能基线：五格式打开/首屏/滚动帧时序 + 内存；2026-12-19 起带基线阈值比较，
# 注册为 CTest（LABELS perf，`ctest -LE perf` 排除），回归数字落 tests/perf/。
# ---------------------------------------------------------------------------
add_executable(test_perf_baseline
    tests/unit/test_perf_baseline.cpp
    src/Core/Theme.cpp
)
target_include_directories(test_perf_baseline PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Core
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App          # app_settings.h（theme.h 传递依赖）
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform
    ${STB_INCLUDE_DIR}
)
target_compile_definitions(test_perf_baseline PRIVATE
    SR_RENDER_BACKEND_SDL=1
    # 基线文件与构建类型：阈值口径依赖它们，缺了基线回归只能退化成纯测量。
    SR_PERF_BASELINE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/tests/perf/perf-baseline.json"
    SR_BUILD_TYPE="$<CONFIG>"
    SR_GIT_HASH="${SR_GIT_HASH}")
target_link_libraries(test_perf_baseline PRIVATE core render lunasvg::lunasvg)
target_compile_features(test_perf_baseline PRIVATE cxx_std_17)
if(WIN32)
    target_link_libraries(test_perf_baseline PRIVATE psapi)
    # 运行期依赖部署：pdfium 只在「exe 目录」与「exe 目录/third_party/pdfium」两处找，
    # 不部署的话 PDF 两本书整段 SKIP，基线里就永久没有 PDF 指标。
    sr_test_deploy_runtime(test_perf_baseline)
endif()
# 性能回归（2026-12-19）：15 帧取 p50/p95，与 tests/perf/perf-baseline.json 比对，
# 超阈值退出码 1。Release 真红；Debug 只警告（SR_PERF_STRICT=1 可强制）。
# 基线由本机 Release 录制（`ctest -R perf_baseline` 前先 --update-baseline）；
# 换机器/换构建类型时元数据不匹配，自动降级为只报告。
add_test(NAME perf_baseline
         COMMAND test_perf_baseline ${SR_TESTDATA_DIR} ${CMAKE_BINARY_DIR}/test-perf-baseline)
set_tests_properties(perf_baseline PROPERTIES
    TIMEOUT 900
    ENVIRONMENT "SR_PERF_FRAMES=15"
    LABELS "perf")

# ---------------------------------------------------------------------------
# P2 修复批回归（2026-12-01）：
#   render_fixes  —— P2-1 像素缓存 / P2-3 宽度稳定键 / P2-13 字体句柄共享所有权
#                    / P2-14 无头渲染语言参数化（Skia 渲染域，随 skia 构建）。
#   platform_timer —— P2-11 平台精确定时器生命周期并发专项（Win32/Linux 同契约）。
# 平台测试按任务约定也注册在本文件。
# ---------------------------------------------------------------------------
add_executable(test_render_fixes
    tests/unit/test_render_fixes.cpp
)
target_include_directories(test_render_fixes PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
    ${STB_INCLUDE_DIR}
)
target_compile_definitions(test_render_fixes PRIVATE SR_RENDER_BACKEND_SDL=1)
target_link_libraries(test_render_fixes PRIVATE core render platform)
target_compile_features(test_render_fixes PRIVATE cxx_std_17)
add_test(NAME render_fixes COMMAND test_render_fixes)

# ---------------------------------------------------------------------------
# SIMP-19 P0：绘制步进与版式宽同源（行宽/命中错位回归守卫）。
# ---------------------------------------------------------------------------
add_executable(test_text_advance_match
    tests/unit/test_text_advance_match.cpp
)
target_include_directories(test_text_advance_match PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
    ${STB_INCLUDE_DIR}
)
target_compile_definitions(test_text_advance_match PRIVATE SR_RENDER_BACKEND_SDL=1)
target_link_libraries(test_text_advance_match PRIVATE core render platform)
target_compile_features(test_text_advance_match PRIVATE cxx_std_17)
add_test(NAME text_advance_match COMMAND test_text_advance_match)

# ---------------------------------------------------------------------------
# 字体服务重构 S2：线程局部 face 池（同线程复用/跨线程独立/每线程上限/并发绘制）。
# ---------------------------------------------------------------------------
add_executable(test_font_thread_pool
    tests/unit/test_font_thread_pool.cpp
)
target_include_directories(test_font_thread_pool PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include/litehtml
    ${STB_INCLUDE_DIR}
)
target_compile_definitions(test_font_thread_pool PRIVATE SR_RENDER_BACKEND_SDL=1)
target_link_libraries(test_font_thread_pool PRIVATE core render platform)
target_compile_features(test_font_thread_pool PRIVATE cxx_std_17)
add_test(NAME font_thread_pool COMMAND test_font_thread_pool)

# ---------------------------------------------------------------------------
# 字体服务 S3：线程字面下的并发排版/绘制回归（4 线程 × 8 轮，产物与单线程基准
# 逐字节比对）。锁从绘制/测量路径撤出后，这条用例是「无竞态、无死锁、产物不变」
# 的守门测试（见 src/Render/SdlFont.h 线程安全字面原语）。
# ---------------------------------------------------------------------------
add_executable(test_font_concurrency
    tests/unit/test_font_concurrency.cpp
)
target_include_directories(test_font_concurrency PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include/litehtml
    ${STB_INCLUDE_DIR}
)
target_compile_definitions(test_font_concurrency PRIVATE SR_RENDER_BACKEND_SDL=1)
target_link_libraries(test_font_concurrency PRIVATE core render platform lunasvg::lunasvg)
target_compile_features(test_font_concurrency PRIVATE cxx_std_17)
add_test(NAME font_concurrency COMMAND test_font_concurrency)

# ---------------------------------------------------------------------------
# SIMP-14 S2：draw_image_rgba 漏斗化前后逐像素等价（参照实现 = 旧内联循环）。
# ---------------------------------------------------------------------------
add_executable(test_image_funnel_match
    tests/unit/test_image_funnel_match.cpp
)
target_include_directories(test_image_funnel_match PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
)
target_link_libraries(test_image_funnel_match PRIVATE core render)
target_compile_features(test_image_funnel_match PRIVATE cxx_std_17)
add_test(NAME image_funnel_match COMMAND test_image_funnel_match)

# ---------------------------------------------------------------------------
# SDL 兼容层落屏像素转换回归（plat::rgb24_to_x32 / plat::rgba32_to_x32）：宽度 1..40
# 全覆盖 + 行尾哨兵，锁定 SIMD 批处理/尾像素/stride 语义（见 test 文件头注释）。
# sdl_compat 仅在构建 wx 主壳时存在。
# ---------------------------------------------------------------------------
if(SIMPLEADER_BUILD_WX)
    add_executable(test_sdl_compat_pixels
        tests/unit/test_sdl_compat_pixels.cpp
    )
    target_include_directories(test_sdl_compat_pixels PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform/SdlCompat
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Render   # SR_BENCH 微基准用 SdlBackend.h
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include/litehtml
    )
    target_link_libraries(test_sdl_compat_pixels PRIVATE sdl_compat platform render)
    if(WIN32)
        target_link_libraries(test_sdl_compat_pixels PRIVATE dwmapi)
    endif()
    target_compile_features(test_sdl_compat_pixels PRIVATE cxx_std_17)
    add_test(NAME sdl_compat_pixels COMMAND test_sdl_compat_pixels)

    # sizer 布局回归：可伸缩项（proportion > 0）的最小长度不得取「当前尺寸」，
    # 否则容器变窄后子窗缩不回去（目录展开时画布仍按全宽排版 → 正文偏右）。
    add_executable(test_sdl_compat_layout
        tests/unit/test_sdl_compat_layout.cpp
    )
    target_include_directories(test_sdl_compat_layout PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform/SdlCompat
    )
    target_link_libraries(test_sdl_compat_layout PRIVATE sdl_compat platform)
    if(WIN32)
        target_link_libraries(test_sdl_compat_layout PRIVATE dwmapi)
    endif()
    target_compile_features(test_sdl_compat_layout PRIVATE cxx_std_17)
    add_test(NAME sdl_compat_layout COMMAND test_sdl_compat_layout)

    # 软画布圆角/椭圆解析覆盖度（抗锯齿）：弧段过渡像素、直边无灰边、
    # 每行覆盖度等于解析弦长、r<1 退回矩形、50% 等值线守恒、单次调用耗时。
    add_executable(test_sdl_compat_rrect
        tests/unit/test_sdl_compat_rrect.cpp
    )
    target_include_directories(test_sdl_compat_rrect PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform/SdlCompat
    )
    target_link_libraries(test_sdl_compat_rrect PRIVATE sdl_compat platform)
    if(WIN32)
        target_link_libraries(test_sdl_compat_rrect PRIVATE dwmapi)
    endif()
    target_compile_features(test_sdl_compat_rrect PRIVATE cxx_std_17)
    add_test(NAME sdl_compat_rrect COMMAND test_sdl_compat_rrect)

    # wxDC 绘制状态不变量：多边形调用不得改坏画笔/画刷/字体/前景色/度量/裁剪
    # （「DrawPolygon 之后 DrawText 落空」这条归因的状态分支由此锁死）。
    add_executable(test_sdl_compat_drawstate
        tests/unit/test_sdl_compat_drawstate.cpp
    )
    target_include_directories(test_sdl_compat_drawstate PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform/SdlCompat
    )
    # render：SIMP-73 的 F1 判据要显式调 render::sdl_detail::font_library().release_all()
<<<<<<< HEAD
    # htmlcore：litehtml 公共头（SdlFont.h 里 include litehtml.h），与 app_wx 同一口径
=======
>>>>>>> simp73-cpp-hardening
    target_link_libraries(test_sdl_compat_drawstate PRIVATE sdl_compat platform render htmlcore)
    if(WIN32)
        target_link_libraries(test_sdl_compat_drawstate PRIVATE dwmapi)
    endif()
    target_compile_features(test_sdl_compat_drawstate PRIVATE cxx_std_17)
    add_test(NAME sdl_compat_drawstate COMMAND test_sdl_compat_drawstate)
endif()

# ---------------------------------------------------------------------------
# F18 竖排标点专项（G8 悬挂 / G9 连续标点压缩 / G10 metrics 居中 + 小假名全量）：
# 布局中性层断言 + 离屏 Skia 样例 PNG。reading_layout.cpp 零 wx 依赖，直接编入。
# ---------------------------------------------------------------------------
add_executable(test_vertical_punct
    tests/unit/test_vertical_punct.cpp
)
target_include_directories(test_vertical_punct PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
    ${STB_INCLUDE_DIR}
    ${SR_TOMLPP_INCLUDE_DIR}   # ReadingLayout.cpp 的 ReadingViewPrefs 走 toml++ 持久化
)
target_compile_definitions(test_vertical_punct PRIVATE SR_RENDER_BACKEND_SDL=1)
target_link_libraries(test_vertical_punct PRIVATE core render platform)
target_compile_features(test_vertical_punct PRIVATE cxx_std_17)
add_test(NAME vertical_punct COMMAND test_vertical_punct)
# 竖排命中/列几何（single source = 缓存的 layout 字形表）+ 源字节偏移：
# 「第 3 列第 5 个字」这类端到端断言就在这里。
add_executable(test_vertical_mapping
    tests/unit/test_vertical_mapping.cpp
)
target_include_directories(test_vertical_mapping PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
    ${STB_INCLUDE_DIR}
    ${SR_TOMLPP_INCLUDE_DIR}
)
target_compile_definitions(test_vertical_mapping PRIVATE SR_RENDER_BACKEND_SDL=1)
target_link_libraries(test_vertical_mapping PRIVATE core render platform)
target_compile_features(test_vertical_mapping PRIVATE cxx_std_17)
add_test(NAME vertical_mapping COMMAND test_vertical_mapping)


find_package(Threads REQUIRED)
add_executable(test_platform_timer
    tests/unit/test_platform_timer.cpp
)
target_include_directories(test_platform_timer PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform
)
target_link_libraries(test_platform_timer PRIVATE platform Threads::Threads)
target_compile_features(test_platform_timer PRIVATE cxx_std_17)
add_test(NAME platform_timer COMMAND test_platform_timer)

# ---------------------------------------------------------------------------
# 字体字面所有权回归（2026-12-18）：EPUB 内嵌 @font-face 在 clear→重新登记后，
# 同一个 FT_Face 被 private_fonts 与 retired_faces 同时引用；释放必须唯一化，
# 否则进程退出时 freetype.dll!FT_Done_Face 访问已释放内存崩溃（见
# docs/perf-architecture-bug-plan-2026-12-18.md）。
# ---------------------------------------------------------------------------
add_executable(test_font_face_lifetime
    tests/unit/test_font_face_lifetime.cpp
)
target_include_directories(test_font_face_lifetime PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
)
target_compile_definitions(test_font_face_lifetime PRIVATE
    SR_RENDER_BACKEND_SDL=1 SR_TESTDATA_DIR="${SR_TESTDATA_DIR}")
target_link_libraries(test_font_face_lifetime PRIVATE core render platform)
target_compile_features(test_font_face_lifetime PRIVATE cxx_std_17)
add_test(NAME font_face_lifetime COMMAND test_font_face_lifetime ${SR_TESTDATA_DIR})

# 字形位图缓存：字节上界 + LRU + 面身份（面复用/指针复用不得串字形）。
# 反向用例：同一字形 id 在两种面上必须取到不同位图；清空/淘汰后重取逐字节相同。
add_executable(test_glyph_cache
    tests/unit/test_glyph_cache.cpp
)
target_include_directories(test_glyph_cache PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform
)
target_compile_definitions(test_glyph_cache PRIVATE
    SR_RENDER_BACKEND_SDL=1 SR_TESTDATA_DIR="${SR_TESTDATA_DIR}")
target_link_libraries(test_glyph_cache PRIVATE core render platform)
target_compile_features(test_glyph_cache PRIVATE cxx_std_17)
add_test(NAME glyph_cache COMMAND test_glyph_cache ${SR_TESTDATA_DIR})

# 包内字面去重判定（纯函数）：同名同大小=同一字面；同名不同大小不得合并（反向用例）。
add_executable(test_font_dedup tests/unit/test_font_dedup.cpp)
target_include_directories(test_font_dedup PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/App)
target_compile_features(test_font_dedup PRIVATE cxx_std_17)
add_test(NAME font_dedup COMMAND test_font_dedup)

# CJK 行内墨迹相对行框/em 盒的位置量尺（只看数，不开 app、不看截图）。
add_executable(test_cjk_baseline tests/unit/test_cjk_baseline.cpp)
target_link_libraries(test_cjk_baseline PRIVATE core render platform)
target_compile_features(test_cjk_baseline PRIVATE cxx_std_17)
add_test(NAME cjk_baseline COMMAND test_cjk_baseline)

# 不同字体混排的量尺（baseline / 字号 / 行框 / 字距 / 回退链 / 标点 / 引号上下文）。
add_executable(test_mixed_script_layout tests/unit/test_mixed_script_layout.cpp)
target_link_libraries(test_mixed_script_layout PRIVATE core render platform)
target_compile_features(test_mixed_script_layout PRIVATE cxx_std_17)
add_test(NAME mixed_script_layout COMMAND test_mixed_script_layout)

# ---------------------------------------------------------------------------
# SIMP-12 B 线：CSS 特性矩阵 / HTML 元素矩阵（litehtml 升级回归网）。
# 均为「排版 → 按 id 读 placement」的几何断言；视觉组用 data/golden-css/<platform>/
# 逐通道 golden（--update-golden 刷新）。探针实现见 tests/unit/HtmlProbe.h。
# ---------------------------------------------------------------------------
foreach(_css_test IN ITEMS test_css_features test_html_elements)
    add_executable(${_css_test} tests/unit/${_css_test}.cpp)
    target_include_directories(${_css_test} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit
        ${STB_INCLUDE_DIR}                     # skia_backend 的 stb_image(_write)
    )
    target_compile_definitions(${_css_test} PRIVATE
        SR_RENDER_BACKEND_SDL=1 SR_TESTDATA_DIR="${SR_TESTDATA_DIR}")
    target_link_libraries(${_css_test} PRIVATE core render lunasvg::lunasvg golden_support)
    target_compile_definitions(${_css_test} PRIVATE
        SR_GOLDEN_LAYOUT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/golden/layout")
    target_compile_features(${_css_test} PRIVATE cxx_std_17)
endforeach()
add_test(NAME css_features COMMAND test_css_features ${SR_TESTDATA_DIR})
add_test(NAME html_elements COMMAND test_html_elements ${SR_TESTDATA_DIR})

# ---------------------------------------------------------------------------
# SIMP-29 阅读状态根：字段表/指纹/「每个设置项一条生效断言」/漏接自检。
# 用真实 litehtml 排版 + 真渲染墨迹做指纹（章高、行数、首行缩进、行末位置、
# 主题色采样），因此链接 core+render；测试头里自带 probe::Page。
# ---------------------------------------------------------------------------
# theme::apply / theme::current 的实现在 src/Core/Theme.cpp，而它归 appcore 库
# （core 库里没有），所以测试要直接编进来——与 tests_features.cmake 的既有做法一致。
# 不要改成链 appcore：那是 App 层库，会把 wx 依赖拖进测试。
add_executable(test_reading_state
    tests/unit/test_reading_state.cpp
    src/Core/Theme.cpp
)
target_include_directories(test_reading_state PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit
    ${STB_INCLUDE_DIR}
)
target_compile_definitions(test_reading_state PRIVATE
    SR_RENDER_BACKEND_SDL=1 SR_TESTDATA_DIR="${SR_TESTDATA_DIR}")
target_link_libraries(test_reading_state PRIVATE core render platform lunasvg::lunasvg)
target_compile_features(test_reading_state PRIVATE cxx_std_17)
add_test(NAME reading_state COMMAND test_reading_state ${SR_TESTDATA_DIR})

# ---------------------------------------------------------------------------
# css_probe：命令行 CSS 生效性探针（非 CTest，人工判读用）。
# 排版 → 按 id 打印 placement，并出一张 PPM 供「预期 vs 实际」对照。
# 用法见 tests/tools/css_probe.cpp 头部。
# ---------------------------------------------------------------------------
add_executable(css_probe tests/tools/css_probe.cpp)
target_include_directories(css_probe PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit
    ${STB_INCLUDE_DIR}
)
target_compile_definitions(css_probe PRIVATE SR_RENDER_BACKEND_SDL=1)
target_link_libraries(css_probe PRIVATE core render lunasvg::lunasvg)
target_compile_features(css_probe PRIVATE cxx_std_17)

# ---------------------------------------------------------------------------
# 宽度原语 SdlFontRec::advance_css（测量与绘制同源）+ 中文避头尾断行切分
# ---------------------------------------------------------------------------
add_executable(test_advance_css
    tests/unit/test_advance_css.cpp
)
target_include_directories(test_advance_css PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
)
target_compile_definitions(test_advance_css PRIVATE SR_RENDER_BACKEND_SDL=1)
target_link_libraries(test_advance_css PRIVATE core render platform)
target_compile_features(test_advance_css PRIVATE cxx_std_17)
add_test(NAME advance_css COMMAND test_advance_css)

# ---------------------------------------------------------------------------
# 中西文间距（绘制侧）：间隙必须进笔位但不进测量
# ---------------------------------------------------------------------------
add_executable(test_cjk_latin_gap
    tests/unit/test_cjk_latin_gap.cpp
)
target_include_directories(test_cjk_latin_gap PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
)
target_compile_definitions(test_cjk_latin_gap PRIVATE SR_RENDER_BACKEND_SDL=1)
target_link_libraries(test_cjk_latin_gap PRIVATE core render platform)
target_compile_features(test_cjk_latin_gap PRIVATE cxx_std_17)
add_test(NAME cjk_latin_gap COMMAND test_cjk_latin_gap)

add_executable(test_kinsoku_split
    tests/unit/test_kinsoku_split.cpp
)
target_include_directories(test_kinsoku_split PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
)
target_compile_definitions(test_kinsoku_split PRIVATE SR_RENDER_BACKEND_SDL=1)
target_link_libraries(test_kinsoku_split PRIVATE render platform)
target_compile_features(test_kinsoku_split PRIVATE cxx_std_17)
add_test(NAME kinsoku_split COMMAND test_kinsoku_split)

# ---------------------------------------------------------------------------
# text-emphasis: dot 绘制回归（litehtml 解析了值却从不绘制的缺口）。
# 判据是「下半带墨量增加 + 不支持形态与对照逐像素同墨量」，不依赖固定坐标。
# ---------------------------------------------------------------------------
add_executable(test_text_emphasis tests/unit/test_text_emphasis.cpp)
target_include_directories(test_text_emphasis PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
    ${STB_INCLUDE_DIR}
)
target_compile_definitions(test_text_emphasis PRIVATE SR_RENDER_BACKEND_SDL=1)
target_link_libraries(test_text_emphasis PRIVATE core render lunasvg::lunasvg)
target_compile_features(test_text_emphasis PRIVATE cxx_std_17)
add_test(NAME text_emphasis COMMAND test_text_emphasis)
# 125% 下字形按设备像素栅格化（不是逻辑像素放大）的守卫：见 test_dpi_sharpness.cpp
add_executable(test_dpi_sharpness
    tests/unit/test_dpi_sharpness.cpp
)
target_include_directories(test_dpi_sharpness PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include/litehtml
)
target_compile_definitions(test_dpi_sharpness PRIVATE SR_RENDER_BACKEND_SDL=1)
target_link_libraries(test_dpi_sharpness PRIVATE core render platform)
target_compile_features(test_dpi_sharpness PRIVATE cxx_std_17)
add_test(NAME dpi_sharpness COMMAND test_dpi_sharpness)

# 中文回退链审计探针（只读）：逐字符打印实际命中的字面族，用于「包内无字体」的中文书。
add_executable(test_font_fallback tests/unit/test_font_fallback.cpp)
target_include_directories(test_font_fallback PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include/litehtml
)
target_compile_definitions(test_font_fallback PRIVATE SR_RENDER_BACKEND_SDL=1)
target_link_libraries(test_font_fallback PRIVATE core render platform)
target_compile_features(test_font_fallback PRIVATE cxx_std_17)
add_test(NAME font_fallback COMMAND test_font_fallback)

# 字体切换的读者视角证据探针：同一本真实中文书的同一章，只切 font-family 渲染两张 PNG，
# 并打印每行字数 / 行高 / 实测行距。参数：<book> [out_dir]。
add_executable(font_switch_probe tests/unit/font_switch_probe.cpp)
target_include_directories(font_switch_probe PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include/litehtml
)
target_compile_definitions(font_switch_probe PRIVATE SR_RENDER_BACKEND_SDL=1)
target_link_libraries(font_switch_probe PRIVATE core render platform)
target_compile_features(font_switch_probe PRIVATE cxx_std_17)

# <ruby> 注音的版式断言：基字宽度不变 / 注音居中在基字上方 / 行盒增高不重叠。
add_executable(test_ruby_layout tests/unit/test_ruby_layout.cpp)
target_include_directories(test_ruby_layout PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/unit
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include/litehtml
    ${STB_INCLUDE_DIR}
)
target_compile_definitions(test_ruby_layout PRIVATE SR_RENDER_BACKEND_SDL=1)
target_link_libraries(test_ruby_layout PRIVATE core render platform lunasvg::lunasvg)
target_compile_features(test_ruby_layout PRIVATE cxx_std_17)
add_test(NAME ruby_layout COMMAND test_ruby_layout)

# ---------------------------------------------------------------------------
# 打开预算守护（SIMP-21 附录 C3.1b）：同一次运行里交替跑「对照书 / 极端输入」，
# 判据只看**比值**（这台 4 核机 CPU 长期被 agent 占满，绝对值不可比）；阈值放
# tests/perf/open-budget.json，代码里不写死。首屏图先断言非平凡（非白像素占比 +
# 墨迹包围盒），避免「一条空页 + 漂亮毫秒数」混过 CI。
#
# 样本（含对照书）全部由 tests/perf/gen_extremes.py 生成到**构建树**，通过 ctest 的
# FIXTURES_SETUP 步骤在跑用例前现生成：既不用把 1.3 MB 生成物塞进版本库，也不再有
# 「夹具被 .gitignore 忽略 → 用例永远 SKIP」这种假绿。缺夹具现在是 FAIL（缺 GUI
# 二进制仍然是 SKIP —— 那是环境，不是缺陷）。
# ---------------------------------------------------------------------------
add_executable(test_open_budget_ratio tests/unit/test_open_budget_ratio.cpp)
target_include_directories(test_open_budget_ratio PRIVATE ${STB_INCLUDE_DIR})
target_compile_definitions(test_open_budget_ratio PRIVATE
    SR_OPEN_BUDGET_CONFIG="${CMAKE_CURRENT_SOURCE_DIR}/tests/perf/open-budget.json")
target_link_libraries(test_open_budget_ratio PRIVATE core)
target_compile_features(test_open_budget_ratio PRIVATE cxx_std_17)

if(WIN32)
    # 本文件比 tests_features.cmake 先 include，Python3_EXECUTABLE 那里才被找出来；
    # 生成样本要它，所以自己找一次（find_package 幂等）。
    find_package(Python3 COMPONENTS Interpreter QUIET)
    set(SR_OPEN_BUDGET_FIXTURES_DIR "${CMAKE_BINARY_DIR}/fixtures/extremes")
    set(SR_OPEN_BUDGET_ENV "SR_OPEN_BUDGET_FIXTURES=${SR_OPEN_BUDGET_FIXTURES_DIR}")
    if(TARGET app_wx)
        list(APPEND SR_OPEN_BUDGET_ENV "SR_OPEN_BUDGET_APP=$<TARGET_FILE:app_wx>")
    endif()
    add_test(NAME open_budget_ratio
             COMMAND test_open_budget_ratio --csv ${CMAKE_BINARY_DIR}/test-open-budget.csv)
    # QUARANTINE：本机常年 cpu_busy 100%，这条比值测试只会吐 CONTENDED-NOT-MEASURED，
    # 一条会撒谎的测试比没有更糟。默认集用 `ctest -LE QUARANTINE` 跳过它；
    # 需要时 `ctest -R open_budget_ratio` 显式点名。
    set_tests_properties(open_budget_ratio PROPERTIES
        TIMEOUT 1800
        LABELS "perf;QUARANTINE"
        SKIP_RETURN_CODE 2
        # 该用例会起真 app_wx 并往共享 TEMP 里写探针文件；即使以后有人用 ctest -j，
        # 也不许它和别的 GUI 用例并行（历史上正是并发探针撞车造成过间歇红）。
        RUN_SERIAL TRUE
        ENVIRONMENT "${SR_OPEN_BUDGET_ENV}")
    if(Python3_EXECUTABLE)
        add_test(NAME open_budget_fixtures
                 COMMAND ${Python3_EXECUTABLE}
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/perf/gen_extremes.py
                         --out ${SR_OPEN_BUDGET_FIXTURES_DIR})
        set_tests_properties(open_budget_fixtures PROPERTIES
            TIMEOUT 300
            LABELS perf
            FIXTURES_SETUP open_budget_samples)
        set_tests_properties(open_budget_ratio PROPERTIES
            FIXTURES_REQUIRED open_budget_samples)
    endif()
endif()
