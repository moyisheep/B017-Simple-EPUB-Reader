# render 静态库 —— SDL/FreeType 渲染后端（Skia 已移除）+ 排版布局 + 数学公式光栅化。
# 不依赖 wx / HostInternal.h；改 App 代码时不重编渲染管线。

set(RENDER_SOURCES
    src/Render/SvgCache.cpp
    src/Render/ImageScaler.cpp
    src/Render/ReadingLayout.cpp
    src/Render/ReadingState.cpp      # SIMP-29 阅读状态根（纯标准库）
    src/Render/VerticalMapping.cpp
    src/Render/HeadlessRenderer.cpp
    src/Engine/MathLayout.cpp
    src/Engine/MathRaster.cpp
    src/Render/SdlFont.cpp
    src/Render/TextBreak.cpp
    src/Render/SdlMetrics.cpp
    src/Render/SdlBackend.cpp
    src/Render/RenderBackend.cpp
)

add_library(render STATIC ${RENDER_SOURCES})
if(MSVC)
    target_compile_options(render PRIVATE $<$<CONFIG:Release>:/Zi>)
endif()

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
        Freetype::Freetype
        harfbuzz::harfbuzz
        Fontconfig::Fontconfig
    PRIVATE
        core
        lunasvg::lunasvg
)

target_compile_features(render PUBLIC cxx_std_17)
target_compile_definitions(render PRIVATE SR_RENDER_BACKEND_SDL=1)

if(MSVC)
    target_compile_options(render PRIVATE /wd4251 /wd4201 /wd4244 /wd4267)
endif()
