# 由 2026-11-30 结构重组从原单文件 app/CMakeLists.txt 机械拆分（行为等价，目标名不变）。
# 2026-12-01 src 源码结构重组：源集路径随职责分域更新（见 docs/src-layout-2026-11-30.md）。

# tests_render.cmake —— 渲染后端 / 排版出图 / 性能探针域测试（由 tests.cmake include）
# 后续并行任务只改本文件即可，避免与其他分域文件冲突。

if(WIN32)
# ---------------------------------------------------------------------------
# 离屏渲染通道回归（render-split-plan 步骤 5）：SoftwareBackend + HeadlessRenderer。
# 基础 HTML→PPM/PNG 出图 + 像素断言，testdata/_t3.html 黄金样本（argv[1] 传入），
# TXTBook 章节与三配色变体。产物保留在 <cwd>/test-output/（SR_TEST_OUT 可覆盖）。
# ---------------------------------------------------------------------------
add_executable(test_headless_render
    src/tests/test_headless_render.cpp
    src/render/software_backend.cpp
    src/render/headless_renderer.cpp
    src/math/math_layout.cpp
)
target_include_directories(test_headless_render PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/math
    ${STB_INCLUDE_DIR}                     # software_backend 的 stb_image_write
)
target_link_libraries(test_headless_render PRIVATE core)   # core PUBLIC 传递 Freetype（ft2build.h）
target_compile_features(test_headless_render PRIVATE cxx_std_20)
add_test(NAME headless_render COMMAND test_headless_render
         ${SR_TESTDATA_DIR})
target_compile_definitions(test_headless_render PRIVATE SR_TESTDATA_DIR="${SR_TESTDATA_DIR}")
endif()

# ---------------------------------------------------------------------------
# batch26（步骤 5 阶段 A）：Skia 后端对照测试——原语直测 + HTML 通道（HeadlessRenderer
# 经 HeadlessBackend::Skia）与 test_headless_render 的 53 项检查对齐，产物 PNG 供
# 与 SoftwareBackend 输出对照（允许合理差异：AA/字距）。SIMPLEADER_BACKEND=skia
# 时随默认构建接入 CTest；=software（回滚）时不编译。
# ---------------------------------------------------------------------------
if(SIMPLEADER_SKIA)
add_executable(test_skia_render
    src/tests/test_skia_render.cpp
    src/render/skia_backend.cpp
    src/render/skia_metrics.cpp
    src/render/headless_renderer.cpp
    src/math/math_layout.cpp
    src/math/math_raster_skia.cpp
)
target_include_directories(test_skia_render PRIVATE
    ${SR_SKIA_SHIM_DIR}                    # software_backend.h → skia_backend.h 转发（必须先于 src/render/）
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
endif()  # SIMPLEADER_SKIA：test_skia_render（skia 后端对照）

# Math 批：自有子集栅格化回归（MathLayout 中性层 + Skia 离屏 PNG）。
# 仅 Skia 后端编入；Software 后端下调级文本路径由 MathLayout 单测口径覆盖。
if(SIMPLEADER_SKIA)
add_executable(test_math_raster
    src/tests/test_math_raster.cpp
    src/math/math_layout.cpp
    src/math/math_raster_skia.cpp
    src/stb_glue/stb_write_impl.cpp
    src/render/skia_metrics.cpp
)
target_include_directories(test_math_raster PRIVATE
    ${SR_SKIA_SHIM_DIR}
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
endif()

# ---------------------------------------------------------------------------
# P2 性能基线探针（离线，不注册进 CTest）：五格式打开/首屏/滚动帧时序 + 内存。
# 渲染后端随 SIMPLEADER_SKIA 条件选择（与 app_wx 同源），不占用回归用例计数。
# ---------------------------------------------------------------------------
add_executable(test_perf_baseline
    src/tests/test_perf_baseline.cpp
    src/theme/theme.cpp
)
target_include_directories(test_perf_baseline PRIVATE
    ${SR_SKIA_SHIM_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/src/render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/theme
    ${CMAKE_CURRENT_SOURCE_DIR}/src/app          # app_settings.h（theme.h 传递依赖）
    ${CMAKE_CURRENT_SOURCE_DIR}/src/platform
    ${STB_INCLUDE_DIR}
)
if(SIMPLEADER_SKIA)
    target_sources(test_perf_baseline PRIVATE
        src/render/skia_backend.cpp
        src/render/skia_metrics.cpp
    )
    target_compile_definitions(test_perf_baseline PRIVATE SR_RENDER_BACKEND_SKIA=1)
    target_link_libraries(test_perf_baseline PRIVATE core unofficial::skia::skia)
else()
    target_sources(test_perf_baseline PRIVATE src/render/software_backend.cpp)
    target_link_libraries(test_perf_baseline PRIVATE core)
endif()
target_compile_features(test_perf_baseline PRIVATE cxx_std_20)
if(WIN32)
    target_link_libraries(test_perf_baseline PRIVATE psapi)
endif()
