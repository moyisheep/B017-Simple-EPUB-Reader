# 由 2026-11-30 结构重组从原单文件 app/CMakeLists.txt 机械拆分（行为等价，目标名不变）。
# 2026-12-01 src 源码结构重组：源集路径随职责分域更新（见 docs/src-layout-2026-11-30.md）。

# tests_render.cmake —— 渲染后端 / 排版出图 / 性能探针域测试（由 tests.cmake include）
# 后续并行任务只改本文件即可，避免与其他分域文件冲突。

if(WIN32)
# ---------------------------------------------------------------------------
# 离屏渲染通道回归（2026-11-30 SoftwareBackend 退役后统一 Skia 后端）：
# SkiaBackend + SkiaMetrics + HeadlessRenderer。基础 HTML→PPM/PNG 出图 + 像素断言，
# testdata/_t3.html 黄金样本（argv[1] 传入），TXTBook 章节与三配色变体。产物保留在
# <cwd>/test-output/（SR_TEST_OUT 可覆盖）。保留独立 CTest 名 headless_render 以维持
# TXTBook 书源离屏渲染覆盖（见 docs/backend-retirement-2026-11-30.md）。
# ---------------------------------------------------------------------------
add_executable(test_headless_render
    src/tests/test_headless_render.cpp
    src/render/skia_backend.cpp
    src/render/skia_metrics.cpp
    src/render/headless_renderer.cpp
    src/math/math_layout.cpp
    src/math/math_raster_skia.cpp
)
target_include_directories(test_headless_render PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/math
    ${STB_INCLUDE_DIR}                     # skia_backend 的 stb_image(_write)
)
target_compile_definitions(test_headless_render PRIVATE SR_RENDER_BACKEND_SKIA=1)
target_link_libraries(test_headless_render PRIVATE core unofficial::skia::skia)
target_compile_features(test_headless_render PRIVATE cxx_std_20)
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
    src/tests/test_skia_render.cpp
    src/render/skia_backend.cpp
    src/render/skia_metrics.cpp
    src/render/headless_renderer.cpp
    src/math/math_layout.cpp
    src/math/math_raster_skia.cpp
)
target_include_directories(test_skia_render PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/math
    ${STB_INCLUDE_DIR}                     # skia_backend 的 stb_image(_write)
)
target_compile_definitions(test_skia_render PRIVATE SR_RENDER_BACKEND_SKIA=1)
target_link_libraries(test_skia_render PRIVATE core unofficial::skia::skia)
target_compile_features(test_skia_render PRIVATE cxx_std_20)
add_test(NAME skia_render COMMAND test_skia_render
         ${SR_TESTDATA_DIR})
target_compile_definitions(test_skia_render PRIVATE SR_TESTDATA_DIR="${SR_TESTDATA_DIR}")

# Math 批：自有子集栅格化回归（MathLayout 中性层 + Skia 离屏 PNG）。
add_executable(test_math_raster
    src/tests/test_math_raster.cpp
    src/math/math_layout.cpp
    src/math/math_raster_skia.cpp
    src/stb_glue/stb_write_impl.cpp
    src/render/skia_metrics.cpp
)
target_include_directories(test_math_raster PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/math
    ${CMAKE_CURRENT_SOURCE_DIR}/src/render
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include/litehtml
    ${STB_INCLUDE_DIR}
)
target_compile_definitions(test_math_raster PRIVATE SR_RENDER_BACKEND_SKIA=1)
target_link_libraries(test_math_raster PRIVATE unofficial::skia::skia platform lunasvg::lunasvg)
target_compile_features(test_math_raster PRIVATE cxx_std_20)
add_test(NAME math_raster COMMAND test_math_raster)

# ---------------------------------------------------------------------------
# P2 性能基线探针（离线，不注册进 CTest）：五格式打开/首屏/滚动帧时序 + 内存。
# 渲染后端固定 Skia（与 app_wx 同源），不占用回归用例计数。
# ---------------------------------------------------------------------------
add_executable(test_perf_baseline
    src/tests/test_perf_baseline.cpp
    src/theme/theme.cpp
    src/render/skia_backend.cpp
    src/render/skia_metrics.cpp
)
target_include_directories(test_perf_baseline PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/theme
    ${CMAKE_CURRENT_SOURCE_DIR}/src/app          # app_settings.h（theme.h 传递依赖）
    ${CMAKE_CURRENT_SOURCE_DIR}/src/platform
    ${STB_INCLUDE_DIR}
)
target_compile_definitions(test_perf_baseline PRIVATE SR_RENDER_BACKEND_SKIA=1)
target_link_libraries(test_perf_baseline PRIVATE core unofficial::skia::skia)
target_compile_features(test_perf_baseline PRIVATE cxx_std_20)
if(WIN32)
    target_link_libraries(test_perf_baseline PRIVATE psapi)
endif()

# ---------------------------------------------------------------------------
# P2 修复批回归（2026-12-01）：
#   render_fixes  —— P2-1 像素缓存 / P2-3 宽度稳定键 / P2-13 字体句柄共享所有权
#                    / P2-14 无头渲染语言参数化（Skia 渲染域，随 skia 构建）。
#   platform_timer —— P2-11 平台精确定时器生命周期并发专项（Win32/Linux 同契约）。
# 平台测试按任务约定也注册在本文件。
# ---------------------------------------------------------------------------
add_executable(test_render_fixes
    src/tests/test_render_fixes.cpp
    src/render/skia_backend.cpp
    src/render/skia_metrics.cpp
    src/render/headless_renderer.cpp
    src/math/math_layout.cpp
    src/math/math_raster_skia.cpp
)
target_include_directories(test_render_fixes PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/math
    ${STB_INCLUDE_DIR}
)
target_compile_definitions(test_render_fixes PRIVATE SR_RENDER_BACKEND_SKIA=1)
target_link_libraries(test_render_fixes PRIVATE core unofficial::skia::skia platform)
target_compile_features(test_render_fixes PRIVATE cxx_std_20)
add_test(NAME render_fixes COMMAND test_render_fixes)

# ---------------------------------------------------------------------------
# F18 竖排标点专项（G8 悬挂 / G9 连续标点压缩 / G10 metrics 居中 + 小假名全量）：
# 布局中性层断言 + 离屏 Skia 样例 PNG。reading_layout.cpp 零 wx 依赖，直接编入。
# ---------------------------------------------------------------------------
add_executable(test_vertical_punct
    src/tests/test_vertical_punct.cpp
    src/render/reading_layout.cpp
    src/render/skia_backend.cpp
    src/render/skia_metrics.cpp
    src/render/headless_renderer.cpp
    src/math/math_layout.cpp
    src/math/math_raster_skia.cpp
)
target_include_directories(test_vertical_punct PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/math
    ${STB_INCLUDE_DIR}
)
target_compile_definitions(test_vertical_punct PRIVATE SR_RENDER_BACKEND_SKIA=1)
target_link_libraries(test_vertical_punct PRIVATE core unofficial::skia::skia platform)
target_compile_features(test_vertical_punct PRIVATE cxx_std_20)
add_test(NAME vertical_punct COMMAND test_vertical_punct)

find_package(Threads REQUIRED)
add_executable(test_platform_timer
    src/tests/test_platform_timer.cpp
)
target_include_directories(test_platform_timer PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/platform
)
target_link_libraries(test_platform_timer PRIVATE platform Threads::Threads)
target_compile_features(test_platform_timer PRIVATE cxx_std_20)
add_test(NAME platform_timer COMMAND test_platform_timer)
