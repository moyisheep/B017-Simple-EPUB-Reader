# SimpleReader —— CMake 骨架（M1-C7）
# 与 SimpleReader.sln / 各 .vcxproj 对齐：MSVC 专用、Unicode 字符集、/utf-8、ConformanceMode(/permissive-)、/MD 运行时库。
# 注意：警告等级按本里程碑要求使用 W4（现有 vcxproj 为 W3），其余设置均以 vcxproj 为准。
cmake_minimum_required(VERSION 3.20)

project(SimpleReader VERSION 1.0.0 LANGUAGES C CXX)

# ---- MSVC 检测：现有 vcxproj 均为 v142 + MSVC 专属开关（/utf-8 等）----
if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    message(FATAL_ERROR
        "SimpleReader 的 CMake 骨架仅支持 MSVC（vcxproj 使用 v142 工具集、/utf-8、Unicode 字符集）。"
        "请使用 Visual Studio 生成器或 MSVC 命令行工具链。当前编译器: ${CMAKE_CXX_COMPILER_ID}")
endif()

cmake_policy(SET CMP0091 NEW)
# vcxproj 运行时库：SimpleReader 显式 MultiThreadedDLL，其余走默认（Release=/MD, Debug=/MDd）
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")

# ---- 字符集：所有 vcxproj CharacterSet=Unicode ----
add_compile_definitions(UNICODE _UNICODE)

# ---- 编译选项：/utf-8 全工程；ConformanceMode=true => /permissive-；W4 按任务要求 ----
add_compile_options(
    "$<$<COMPILE_LANG_AND_ID:C,MSVC>:/W4>"
    "$<$<COMPILE_LANG_AND_ID:C,MSVC>:/utf-8>"
    "$<$<COMPILE_LANG_AND_ID:C,MSVC>:/permissive->"
    "$<$<COMPILE_LANG_AND_ID:CXX,MSVC>:/W4>"
    "$<$<COMPILE_LANG_AND_ID:CXX,MSVC>:/utf-8>"
    "$<$<COMPILE_LANG_AND_ID:CXX,MSVC>:/permissive->"
)

# ---- 依赖 ----
# miniz / tinyxml2 / lunasvg / BLAKE3 / Boost.Algorithm / cmark-gfm / stb 在仓库中没有源码副本
# （已全树确认），与现有 vcxproj 时代的构建一致，全部经 vcpkg 提供；gumbo 例外：
# vcpkg 有 gumbo 端口但无 CMake config，且现有 litehtml.vcxproj 直接内嵌 gumbo 源码，
# 因此 core 仍按 litehtml.vcxproj 编译内嵌 gumbo 源码，不链接 vcpkg 的 gumbo。
# pdfium 不进 vcpkg：运行时 LoadLibraryW("pdfium.dll") 动态加载，链接期零依赖；
# 预编译 DLL 在 third_party/pdfium/，由 app_win 的 POST_BUILD 步骤部署（对齐 vcxproj 的 xcopy）。
find_package(miniz CONFIG REQUIRED)                 # miniz::miniz
find_package(tinyxml2 CONFIG REQUIRED)              # tinyxml2::tinyxml2
find_package(lunasvg CONFIG REQUIRED)               # lunasvg::lunasvg
find_package(Freetype CONFIG REQUIRED)              # Freetype::Freetype
find_package(unofficial-sqlite3 CONFIG REQUIRED)    # unofficial::sqlite3::sqlite3
find_package(cmark-gfm CONFIG REQUIRED)             # libcmark-gfm
find_package(cmark-gfm-extensions CONFIG REQUIRED)  # libcmark-gfm-extensions
find_package(blake3 CONFIG REQUIRED)                # BLAKE3::blake3
find_package(Boost CONFIG REQUIRED)                 # Boost::boost（仅头文件用法：boost/algorithm/string.hpp）
find_path(STB_INCLUDE_DIR stb_image.h REQUIRED)     # stb 无 CMake config，仅头文件

# ---------------------------------------------------------------------------
# core 静态库 = Book/*.cpp + litehtml 源码（含内嵌 gumbo）+ MML2SVG 源码
# 分组沿用现有 vcxproj（litehtml.vcxproj 内嵌 gumbo；MML2SVG.vcxproj 单文件）
# ---------------------------------------------------------------------------
set(CORE_BOOK_SOURCES
    Book/BookFactory.cpp
    Book/CBZBook.cpp
    Book/CBRBook.cpp
    Book/PDFBook.cpp
    Book/CHMBook.cpp
    Book/RarUnpack.cpp
    Book/DJVUBook.cpp
    Book/DjVuCodec.cpp
    Book/DjVuIW44.cpp
    Book/EPUBBook.cpp
    Book/HtmlBook.cpp
    Book/MarkdownBook.cpp
    Book/MOBIBook.cpp
    Book/TXTBook.cpp
    Book/stb_image_impl.cpp
)

set(CORE_LITEHTML_SOURCES
    litehtml/src/background.cpp
    litehtml/src/codepoint.cpp
    litehtml/src/css_borders.cpp
    litehtml/src/css_length.cpp
    litehtml/src/css_parser.cpp
    litehtml/src/css_properties.cpp
    litehtml/src/css_selector.cpp
    litehtml/src/css_tokenizer.cpp
    litehtml/src/document.cpp
    litehtml/src/document_container.cpp
    litehtml/src/element.cpp
    litehtml/src/el_anchor.cpp
    litehtml/src/el_base.cpp
    litehtml/src/el_before_after.cpp
    litehtml/src/el_body.cpp
    litehtml/src/el_break.cpp
    litehtml/src/el_cdata.cpp
    litehtml/src/el_comment.cpp
    litehtml/src/el_div.cpp
    litehtml/src/el_font.cpp
    litehtml/src/el_image.cpp
    litehtml/src/el_link.cpp
    litehtml/src/el_para.cpp
    litehtml/src/el_script.cpp
    litehtml/src/el_space.cpp
    litehtml/src/el_style.cpp
    litehtml/src/el_table.cpp
    litehtml/src/el_td.cpp
    litehtml/src/el_text.cpp
    litehtml/src/el_title.cpp
    litehtml/src/el_tr.cpp
    litehtml/src/encodings.cpp
    litehtml/src/flex_item.cpp
    litehtml/src/flex_line.cpp
    litehtml/src/formatting_context.cpp
    litehtml/src/gradient.cpp
    litehtml/src/html.cpp
    litehtml/src/html_microsyntaxes.cpp
    litehtml/src/html_tag.cpp
    litehtml/src/iterators.cpp
    litehtml/src/line_box.cpp
    litehtml/src/media_query.cpp
    litehtml/src/num_cvt.cpp
    litehtml/src/render_block.cpp
    litehtml/src/render_block_context.cpp
    litehtml/src/render_flex.cpp
    litehtml/src/render_image.cpp
    litehtml/src/render_inline_context.cpp
    litehtml/src/render_item.cpp
    litehtml/src/render_table.cpp
    litehtml/src/render_text.cpp
    litehtml/src/string_id.cpp
    litehtml/src/strtod.cpp
    litehtml/src/style.cpp
    litehtml/src/stylesheet.cpp
    litehtml/src/table.cpp
    litehtml/src/url.cpp
    litehtml/src/url_path.cpp
    litehtml/src/utf8_strings.cpp
    litehtml/src/web_color.cpp
)

set(CORE_GUMBO_SOURCES
    litehtml/src/gumbo/src/attribute.c
    litehtml/src/gumbo/src/char_ref.c
    litehtml/src/gumbo/src/char_ref_gperf.c
    litehtml/src/gumbo/src/error.c
    litehtml/src/gumbo/src/parser.c
    litehtml/src/gumbo/src/string_buffer.c
    litehtml/src/gumbo/src/string_piece.c
    litehtml/src/gumbo/src/tag.c
    litehtml/src/gumbo/src/tokenizer.c
    litehtml/src/gumbo/src/utf8.c
    litehtml/src/gumbo/src/util.c
    litehtml/src/gumbo/src/vector.c
)

set(CORE_MML2SVG_SOURCES
    MML2SVG/MML2SVG.cpp
)

add_library(core STATIC
    ${CORE_BOOK_SOURCES}
    ${CORE_LITEHTML_SOURCES}
    ${CORE_GUMBO_SOURCES}
    ${CORE_MML2SVG_SOURCES}
)

source_group("Book" FILES ${CORE_BOOK_SOURCES})
source_group("litehtml" FILES ${CORE_LITEHTML_SOURCES})
source_group("litehtml/gumbo" FILES ${CORE_GUMBO_SOURCES})
source_group("MML2SVG" FILES ${CORE_MML2SVG_SOURCES})

# 包含目录对齐 litehtml.vcxproj：src/gumbo/visualc/include、src/gumbo/src、include/litehtml、include
# 以及 SimpleReader.vcxproj 引用的 Book / ReadingRecorder / MML2SVG 目录
target_include_directories(core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/litehtml/include
        ${CMAKE_CURRENT_SOURCE_DIR}/litehtml/include/litehtml
        ${CMAKE_CURRENT_SOURCE_DIR}/Book
        ${CMAKE_CURRENT_SOURCE_DIR}/MML2SVG
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/litehtml/src/gumbo/src
        ${CMAKE_CURRENT_SOURCE_DIR}/litehtml/src/gumbo/visualc/include
        ${STB_INCLUDE_DIR}
)

# Book/litehtml 源码用到的第三方库统一挂在 core 上（PUBLIC），app_win 经传递自动获得
target_link_libraries(core
    PUBLIC
        miniz::miniz
        tinyxml2::tinyxml2
        lunasvg::lunasvg
        Freetype::Freetype
        BLAKE3::blake3
        libcmark-gfm
        libcmark-gfm-extensions
        Boost::boost
        unofficial::sqlite3::sqlite3
)

# vcxproj 语言标准：Book/SimpleReader=stdcpp20，litehtml/MML2SVG/ReadingRecorder=stdcpp17。
# 合并进单个 core 后统一用 C++20（C++20 向上兼容 C++17；见 BUILD-CMAKE.md 已知差异）
target_compile_features(core PUBLIC cxx_std_20)
set_target_properties(core PROPERTIES C_STANDARD 11)

# ---------------------------------------------------------------------------
# recorder 静态库 = ReadingRecorder.vcxproj（C++17，依赖 sqlite3）
# ---------------------------------------------------------------------------
add_library(recorder STATIC
    ReadingRecorder/ReadingRecorder.cpp
)
target_include_directories(recorder
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/ReadingRecorder
)
target_link_libraries(recorder
    PUBLIC
        unofficial::sqlite3::sqlite3
)
target_compile_features(recorder PUBLIC cxx_std_17)

# ---------------------------------------------------------------------------
# app_win 可执行程序 = SimpleReader.vcxproj（Win32 GUI 入口 wWinMain，过渡期主程序）
# x64 Release 配置 SubSystem=Windows；POST_BUILD 部署 lang 语言包与 pdfium.dll
# ---------------------------------------------------------------------------
set(APP_WIN_SOURCES
    SimpleReader/AppBootstrap.cpp
    SimpleReader/AppSettings.cpp
    SimpleReader/Lang.cpp
    SimpleReader/StatsPanel.cpp
    SimpleReader/AppStates.cpp
    SimpleReader/FontDialog.cpp
    SimpleReader/FontPanel.cpp
    SimpleReader/HomePage.cpp
    SimpleReader/ImageView.cpp
    SimpleReader/main.cpp
    SimpleReader/MainWindow.cpp
    SimpleReader/MemoryFontLoader.cpp
    SimpleReader/RenderHost.cpp
    SimpleReader/ScrollBar.cpp
    SimpleReader/SimpleContainer.cpp
    SimpleReader/Timer.cpp
    SimpleReader/TocPanel.cpp
    SimpleReader/Tools.cpp
    SimpleReader/Tooltip.cpp
    SimpleReader/ViewWindow.cpp
    SimpleReader/VirtualDoc.cpp
)

add_executable(app_win WIN32
    ${APP_WIN_SOURCES}
    SimpleReader/resource.rc
)

source_group("SimpleReader" FILES ${APP_WIN_SOURCES})
source_group("SimpleReader/res" FILES SimpleReader/resource.rc)

target_include_directories(app_win
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/SimpleReader
        ${CMAKE_CURRENT_SOURCE_DIR}/SimpleReader/res   # 对齐 vcxproj Release|x64 的 ./res 包含目录
        ${CMAKE_CURRENT_SOURCE_DIR}/litehtml/include
        ${CMAKE_CURRENT_SOURCE_DIR}/Book
        ${CMAKE_CURRENT_SOURCE_DIR}/ReadingRecorder
        ${CMAKE_CURRENT_SOURCE_DIR}/MML2SVG
        ${STB_INCLUDE_DIR}
)
target_compile_features(app_win PRIVATE cxx_std_20)

# Direct2D/DirectWrite/D3D11/DXGI/GDI+/winmm/Wincodec/Shlwapi 由源码 include 证明；
# user32/gdi32/shell32/ole32/comdlg32/advapi32/uuid 由 CMake 默认链接
target_link_libraries(app_win
    PRIVATE
        core
        recorder
        d2d1
        dwrite
        d3d11
        dxgi
        gdiplus
        winmm
        windowscodecs
        shlwapi
)

# 对齐 SimpleReader.vcxproj 的 PostBuildEvent：部署 lang 语言包与 third_party/pdfium/pdfium.dll
add_custom_command(TARGET app_win POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            ${CMAKE_CURRENT_SOURCE_DIR}/lang
            $<TARGET_FILE_DIR:app_win>/lang
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${CMAKE_CURRENT_SOURCE_DIR}/third_party/pdfium/pdfium.dll
            $<TARGET_FILE_DIR:app_win>
    COMMENT "Deploy lang packs and pdfium.dll"
)

# ---------------------------------------------------------------------------
# app_wx 可执行程序（M3）：wxWidgets UI 壳（第二可执行入口，不替代 app_win）。
# 源码 = ui/* 壳层 + 渲染管线/支撑模块；不含旧入口 main.cpp / MainWindow.cpp。
# SIMPLEADER_BUILD_WX 默认 ON；vcpkg 未装 wxwidgets 时降级为警告，不影响 app_win。
# ---------------------------------------------------------------------------
option(SIMPLEADER_BUILD_WX "构建 wxWidgets UI 壳 app_wx" ON)

if(SIMPLEADER_BUILD_WX)
    find_package(wxWidgets CONFIG QUIET COMPONENTS core base)
    if(wxWidgets_FOUND)
        set(APP_WX_SOURCES
            ui/wx_main.cpp
            ui/wx_shell.cpp
            SimpleReader/Theme.cpp
            SimpleReader/RenderHost.cpp
            SimpleReader/ViewWindow.cpp
            SimpleReader/SimpleContainer.cpp
            SimpleReader/VirtualDoc.cpp
            SimpleReader/TocPanel.cpp
            SimpleReader/ScrollBar.cpp
            SimpleReader/Tooltip.cpp
            SimpleReader/ImageView.cpp
            SimpleReader/FontPanel.cpp
            SimpleReader/FontDialog.cpp
            SimpleReader/StatsPanel.cpp
            SimpleReader/HomePage.cpp
            SimpleReader/AppBootstrap.cpp
            SimpleReader/AppSettings.cpp
            SimpleReader/AppStates.cpp
            SimpleReader/Tools.cpp
            SimpleReader/Timer.cpp
            SimpleReader/MemoryFontLoader.cpp
            SimpleReader/Lang.cpp
        )

        add_executable(app_wx WIN32
            ${APP_WX_SOURCES}
            SimpleReader/resource.rc
        )

        source_group("ui" FILES ui/wx_main.cpp ui/wx_shell.cpp)
        source_group("SimpleReader" FILES ${APP_WX_SOURCES})

        target_include_directories(app_wx
            PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/ui
                ${CMAKE_CURRENT_SOURCE_DIR}/SimpleReader
                ${CMAKE_CURRENT_SOURCE_DIR}/SimpleReader/res
                ${CMAKE_CURRENT_SOURCE_DIR}/litehtml/include
                ${CMAKE_CURRENT_SOURCE_DIR}/Book
                ${CMAKE_CURRENT_SOURCE_DIR}/ReadingRecorder
                ${CMAKE_CURRENT_SOURCE_DIR}/MML2SVG
                ${STB_INCLUDE_DIR}
        )
        target_compile_features(app_wx PRIVATE cxx_std_20)

        target_link_libraries(app_wx
            PRIVATE
                core
                recorder
                wx::core
                wx::base
                d2d1
                dwrite
                d3d11
                dxgi
                gdiplus
                winmm
                windowscodecs
                shlwapi
        )

        # 与 app_win 相同的运行时部署（lang 语言包 + pdfium.dll）
        add_custom_command(TARGET app_wx POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                    ${CMAKE_CURRENT_SOURCE_DIR}/lang
                    $<TARGET_FILE_DIR:app_wx>/lang
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/pdfium/pdfium.dll
                    $<TARGET_FILE_DIR:app_wx>
            COMMENT "Deploy lang packs and pdfium.dll (app_wx)"
        )
    else()
        message(WARNING
            "SIMPLEADER_BUILD_WX=ON 但未找到 wxWidgets（vcpkg 依赖可能未安装完成），"
            "已跳过 app_wx 目标；app_win 不受影响。")
    endif()
endif()

# ---------------------------------------------------------------------------
# platform 适配层（E7 跨平台，见 docs/cross-platform-plan.md 步骤 1）
# UTF 转换为纯标准实现；win32/linux 后端按平台各留一份（各自整文件被条件编译隔离）
# ---------------------------------------------------------------------------
add_library(platform STATIC
    platform/utf.cpp
    platform/win32/PlatformWin32.cpp
    platform/linux/PlatformLinux.cpp
)
target_include_directories(platform PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/platform)
target_compile_features(platform PUBLIC cxx_std_20)

# 平台层单测（独立小目标，不影响主构建产物）
add_executable(test_utf tests/test_utf.cpp)
target_link_libraries(test_utf PRIVATE platform)
set_target_properties(test_utf PROPERTIES EXCLUDE_FROM_DEFAULT_BUILD TRUE)
