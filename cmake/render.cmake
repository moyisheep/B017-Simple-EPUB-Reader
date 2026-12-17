# render 静态库 —— Skia 渲染后端 + 排版布局 + 数学公式光栅化。
# 不依赖 wx / HostInternal.h；改 App 代码时不重编 Skia 渲染管线。

set(RENDER_SOURCES
    src/Render/SkiaBackend.cpp
    src/Render/SvgCache.cpp
    src/Render/SkiaMetrics.cpp
    src/Render/ReadingLayout.cpp
    src/Render/HeadlessRenderer.cpp
    src/Engine/MathLayout.cpp
    src/Engine/MathRasterSkia.cpp
    # SDL 渲染后端（替代 Skia，增量构建中；达标后切换并移除 Skia）
    src/Render/SdlFont.cpp
    src/Render/SdlMetrics.cpp
    src/Render/SdlBackend.cpp
    src/Render/RenderBackend.cpp
)

add_library(render STATIC ${RENDER_SOURCES})

target_include_directories(render
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Render
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform
        ${SR_TOMLPP_INCLUDE_DIR}
        ${STB_INCLUDE_DIR}
)

target_link_libraries(render
    PUBLIC
        platform
        unofficial::skia::skia
    PRIVATE
        core
        lunasvg::lunasvg
        Freetype::Freetype
        harfbuzz::harfbuzz
        Fontconfig::Fontconfig
)

target_compile_features(render PUBLIC cxx_std_17)
target_compile_definitions(render PRIVATE SR_RENDER_BACKEND_SKIA=1)

if(MSVC)
    # Skia 头固有告警（/external:W0 对以下码不生效）
    target_compile_options(render PRIVATE /wd4251 /wd4201 /wd4244 /wd4267)
endif()
