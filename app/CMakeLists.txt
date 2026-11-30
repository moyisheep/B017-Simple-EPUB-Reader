# SimpleReader —— CMake 构建（单 wx 壳 / Windows + Linux 双平台）
# Unicode 字符集、/utf-8、/permissive-、/MD 仅在 Windows/MSVC 下生效；
# Linux 走 GCC/Clang + wxGTK3 + 软件渲染后端。
cmake_minimum_required(VERSION 3.20)

project(SimpleReader VERSION 1.0.0 LANGUAGES C CXX)

# 可观测性批：崩溃 meta 静态快照（版本 / git 短哈希 / 构建类型）编译期注入。
find_package(Git QUIET)
if(GIT_EXECUTABLE)
    execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse --short HEAD
                    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                    OUTPUT_VARIABLE SR_GIT_HASH
                    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
endif()
if(NOT SR_GIT_HASH)
    set(SR_GIT_HASH "unknown")
endif()

# ---- 编译器分支：MSVC 沿用 vcxproj 开关，其余编译器用等价告警级别 ----
if(MSVC)
    cmake_policy(SET CMP0091 NEW)
    # vcxproj 运行时库：Release=/MD, Debug=/MDd
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
    add_compile_options(
        "$<$<COMPILE_LANG_AND_ID:C,MSVC>:/W4>"
        "$<$<COMPILE_LANG_AND_ID:C,MSVC>:/utf-8>"
        "$<$<COMPILE_LANG_AND_ID:C,MSVC>:/permissive->"
        "$<$<COMPILE_LANG_AND_ID:CXX,MSVC>:/W4>"
        "$<$<COMPILE_LANG_AND_ID:CXX,MSVC>:/utf-8>"
        "$<$<COMPILE_LANG_AND_ID:CXX,MSVC>:/permissive->"
    )
else()
    add_compile_options(-Wall -Wextra)
endif()

# ---- 字符集：仅 Windows 需要 UNICODE 宏 ----
if(WIN32)
    add_compile_definitions(UNICODE _UNICODE)
    # E2：wx/msw/wrapwin.h 要求 winsock2.h 先于 windows.h（否则 sockaddr 等双重定义，
    # 全量重建时在 wx_main.cpp 等暴露）。工程无人用 Winsock，定义 _WINSOCKAPI_ 让
    # windows.h 跳过 winsock.h，wx 的 winsock2.h 先序逻辑自洽，任意 include 顺序均安全。
    add_compile_definitions(_WINSOCKAPI_)
endif()

# ---- 壳选择：wx 为唯一主壳（Win32 原生壳已退役删除）----
option(SIMPLEADER_ENABLE_JS "启用 EPUB 章节 JavaScript 执行（quickjs-ng 沙箱）" ON)

# ---------------------------------------------------------------------------
# 渲染后端选择（batch26 / 跨平台步骤 5 阶段 A）
#   SIMPLEADER_BACKEND = auto | software | skia（默认 auto，回滚开关 = 显式 software）：
#     auto    ：Windows→software（D2D 主路径不变）；Linux→探测 unofficial-skia，
#               找到即用 skia，找不到回退 software（并提示）。
#     software：SoftwareBackend（历史行为，Windows/Linux 通用离屏通道）
#     skia    ：Linux app_wx 与 HeadlessRenderer 通道走 SkiaBackend+SkiaMetrics
#               （batch22 缺口 #1/#2/#3/#4/#6 由 Skia 原生覆盖）；Windows app_wx
#               保持 D2D 主路径不变，skia 仅接入 test_skia_render 对照测试。
#   Windows 依赖：vcpkg skia（classic 模式 x64-windows-rel，见 batch26 报告）；
#   Linux 依赖：vcpkg x64-linux 或直编产物（~/skia-install）经 CMAKE_PREFIX_PATH 接入。
# ---------------------------------------------------------------------------
if(NOT DEFINED SIMPLEADER_BACKEND OR SIMPLEADER_BACKEND STREQUAL "")
    set(SIMPLEADER_BACKEND "auto")
endif()
set(SIMPLEADER_BACKEND "${SIMPLEADER_BACKEND}" CACHE STRING "渲染后端: auto | software | skia" FORCE)
set(SIMPLEADER_SKIA OFF)
if(SIMPLEADER_BACKEND STREQUAL "skia")
    find_package(unofficial-skia CONFIG REQUIRED)
    set(SIMPLEADER_SKIA ON)
    message(STATUS "SimpleReader render backend: skia (unofficial-skia: ${unofficial-skia_DIR})")
elseif(SIMPLEADER_BACKEND STREQUAL "auto")
    # batch31 替换 R1：auto = 探测 unofficial-skia（两平台一致），找到即用 skia
    #（用户决策：开始替换 SoftwareBackend/D2D 引入 skia；D2D 路径暂时取消），
    # 找不到回退 software（Windows GUI 仍走 D2DBackend——回滚开关）
    find_package(unofficial-skia CONFIG QUIET)
    if(unofficial-skia_FOUND)
        set(SIMPLEADER_SKIA ON)
        message(STATUS "SimpleReader render backend: skia (auto-detected: ${unofficial-skia_DIR})")
    else()
        if(WIN32)
            set(SIMPLEADER_SKIA OFF)
            message(STATUS "SimpleReader render backend: software (auto; Windows GUI 回退 D2D 主路径——skia 未安装，回滚口保留)")
        else()
            message(STATUS "SimpleReader render backend: software (auto; unofficial-skia 未找到，如需 skia 请安装或设 SIMPLEADER_BACKEND=skia)")
        endif()
    endif()
else()
    message(STATUS "SimpleReader render backend: software")
endif()

# skia 模式转发头（SoftwareBackend.h → SkiaBackend.h）：生成到二进制目录并置于
# include 路径 src/render/ 之前，使既有 #include "SoftwareBackend.h"（src/ui/wx_portable_host.cpp、
# HeadlessRenderer.cpp、src/tests/test_linux_book_smoke.cpp）零改动落到 Skia 后端。
set(SR_SKIA_SHIM_DIR ${CMAKE_CURRENT_BINARY_DIR}/skia_shim)
if(SIMPLEADER_SKIA)
    file(MAKE_DIRECTORY ${SR_SKIA_SHIM_DIR})
    file(WRITE "${SR_SKIA_SHIM_DIR}/SoftwareBackend.h" "\
// 生成头（CMake configure 产物，SIMPLEADER_BACKEND=skia）：SoftwareBackend.h 转发到
// SkiaBackend.h，SoftwareRenderTarget 别名 SkiaRenderTarget（src/ui/** 源码零改动切后端）。
#pragma once
#include \"SkiaBackend.h\"
namespace render {
using SoftwareRenderTarget = SkiaRenderTarget;
using DecodedImage = SkiaDecodedImage;
inline std::unique_ptr<IMetrics> create_software_metrics() { return create_skia_metrics(); }
inline std::unique_ptr<SoftwareRenderTarget> create_software_target(int w, int h) {
    return create_skia_target(w, h);
}
} // namespace render
")
endif()

# ---- 依赖 ----
# miniz / tinyxml2 / lunasvg / BLAKE3 / Boost.Algorithm / cmark-gfm / stb 在仓库中没有源码副本
# （已全树确认），与现有 vcxproj 时代的构建一致，全部经 vcpkg 提供；gumbo 例外：
# vcpkg 有 gumbo 端口但无 CMake config，且现有 litehtml.vcxproj 直接内嵌 gumbo 源码，
# 因此 core 仍按 litehtml.vcxproj 编译内嵌 gumbo 源码，不链接 vcpkg 的 gumbo。
# pdfium 不进 vcpkg：运行时 LoadLibraryW("pdfium.dll") 动态加载，链接期零依赖；
# 预编译 DLL 在 third_party/pdfium/，由 app_wx 的 POST_BUILD 步骤部署（对齐 vcxproj 的 xcopy）。
# ---- Linux 依赖来源（M-4 实测 Debian 12，见 docs/reports/batch13-linux-build.md）----
#   miniz / lunasvg / blake3 / qjs(quickjs-ng)：源码构建安装到 /usr/local（miniz 自带
#   CONFIG；lunasvg 2.3.9 上游不导出 config、BLAKE3 c 版无导出 → 手写 config）；
#   tinyxml2 / Boost / cmark-gfm(+extensions)：apt 系统包（tinyxml2/Boost 自带 CONFIG，
#   cmark-gfm 系列手写 config）；freetype / sqlite3 / wxGTK3：apt 系统包无 CONFIG，
#   走 CMake 内置模块（FindFreetype/FindSQLite3/FindwxWidgets）。
if(WIN32)
    find_package(miniz CONFIG REQUIRED)                 # miniz::miniz
    find_package(tinyxml2 CONFIG REQUIRED)              # tinyxml2::tinyxml2
    find_package(lunasvg CONFIG REQUIRED)               # lunasvg::lunasvg
    find_package(Freetype CONFIG REQUIRED)              # Freetype::Freetype
    find_package(unofficial-sqlite3 CONFIG REQUIRED)    # unofficial::sqlite3::sqlite3
    find_package(cmark-gfm CONFIG REQUIRED)             # libcmark-gfm
    find_package(cmark-gfm-extensions CONFIG REQUIRED)  # libcmark-gfm-extensions
    find_package(blake3 CONFIG REQUIRED)                # BLAKE3::blake3
    find_package(Boost CONFIG REQUIRED)                 # Boost::boost（仅头文件用法：boost/algorithm/string.hpp）
    set(SR_SQLITE_TARGET unofficial::sqlite3::sqlite3)
else()
    find_package(miniz CONFIG REQUIRED)                 # /usr/local/lib/cmake/miniz → miniz::miniz
    find_package(tinyxml2 CONFIG REQUIRED)              # apt libtinyxml2-dev → tinyxml2::tinyxml2
    find_package(lunasvg CONFIG REQUIRED)               # /usr/local/lib/cmake/lunasvg（手写）→ lunasvg::lunasvg
    find_package(Freetype MODULE REQUIRED)              # apt libfreetype-dev 无 config → FindFreetype → Freetype::Freetype
    find_package(cmark-gfm CONFIG REQUIRED)             # /usr/local/lib/cmake/cmark-gfm（手写）→ libcmark-gfm
    find_package(cmark-gfm-extensions CONFIG REQUIRED)  # /usr/local/lib/cmake/cmark-gfm-extensions（手写）→ libcmark-gfm-extensions
    find_package(blake3 CONFIG REQUIRED)                # /usr/local/lib/cmake/blake3（手写）→ blake3::blake3
    find_package(Boost CONFIG REQUIRED)                 # apt libboost-dev → Boost::boost
    find_package(SQLite3 REQUIRED)                      # apt libsqlite3-dev 无 config → FindSQLite3 → SQLite::SQLite3
    set(SR_SQLITE_TARGET SQLite::SQLite3)
endif()
# stb 无 CMake config，仅头文件；PATH_SUFFIXES stb 兼容 apt libstb-dev 的 /usr/include/stb 布局
find_path(STB_INCLUDE_DIR stb_image.h PATH_SUFFIXES stb REQUIRED)

# toml++ v3.4.0 单头（third_party/tomlpp/toml.hpp，设置持久化引擎；无 CMake config）
set(SR_TOMLPP_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/tomlpp)

# JS 执行引擎：quickjs-ng（vcpkg 端口 qjs）。缺失时降级为「不执行脚本」，
# 保证未安装 JS 依赖的环境仍能构建阅读器主体。
if(SIMPLEADER_ENABLE_JS)
    find_package(qjs CONFIG QUIET)
    if(NOT qjs_FOUND)
        message(WARNING
            "SIMPLEADER_ENABLE_JS=ON 但未找到 quickjs-ng（qjs CONFIG）；"
            "本轮将禁用 JS 执行，章节仍可正常阅读。安装 vcpkg 端口 quickjs-ng 后重新配置即可启用。")
    endif()
endif()
if(SIMPLEADER_ENABLE_JS AND qjs_FOUND)
    set(SIMPLEADER_JS_ENABLED TRUE)
else()
    set(SIMPLEADER_JS_ENABLED FALSE)
endif()

# ---------------------------------------------------------------------------
# core 静态库 = src/Book/*.cpp + litehtml 源码（含内嵌 gumbo）+ MML2SVG 源码
# 分组沿用现有 vcxproj（litehtml.vcxproj 内嵌 gumbo；MML2SVG.vcxproj 单文件）
# ---------------------------------------------------------------------------
set(CORE_BOOK_SOURCES
    src/Book/RarUnpack.cpp
    src/Book/stb_image_impl.cpp
    src/Book/DjVuIW44.cpp
)

# Book 全量源集（batch14 起两平台通用：TextUtil.h 收敛 platform 层，调用点
# 经 os_path/fopen_utf8 边界，PDFBook 的 pdfium 加载按 _WIN32 分支 dlopen；
# M-4 时代的 WIN32 门已移除——此前失败清单见 docs/reports/batch13-linux-build.md §4）
list(APPEND CORE_BOOK_SOURCES
    src/Book/BookFactory.cpp
    src/Book/CBZBook.cpp
    src/Book/CBRBook.cpp
    src/Book/PDFBook.cpp
    src/Book/CHMBook.cpp
    src/Book/DJVUBook.cpp
    src/Book/DjVuCodec.cpp
    src/Book/EPUBBook.cpp
    src/Book/HtmlBook.cpp
    src/Book/MarkdownBook.cpp
    src/Book/MOBIBook.cpp
    src/Book/TXTBook.cpp
)

set(CORE_LITEHTML_SOURCES
    third_party/litehtml/src/background.cpp
    third_party/litehtml/src/codepoint.cpp
    third_party/litehtml/src/css_borders.cpp
    third_party/litehtml/src/css_length.cpp
    third_party/litehtml/src/css_parser.cpp
    third_party/litehtml/src/css_properties.cpp
    third_party/litehtml/src/css_selector.cpp
    third_party/litehtml/src/css_tokenizer.cpp
    third_party/litehtml/src/document.cpp
    third_party/litehtml/src/document_container.cpp
    third_party/litehtml/src/element.cpp
    third_party/litehtml/src/el_anchor.cpp
    third_party/litehtml/src/el_base.cpp
    third_party/litehtml/src/el_before_after.cpp
    third_party/litehtml/src/el_body.cpp
    third_party/litehtml/src/el_break.cpp
    third_party/litehtml/src/el_cdata.cpp
    third_party/litehtml/src/el_comment.cpp
    third_party/litehtml/src/el_div.cpp
    third_party/litehtml/src/el_font.cpp
    third_party/litehtml/src/el_image.cpp
    third_party/litehtml/src/el_link.cpp
    third_party/litehtml/src/el_para.cpp
    third_party/litehtml/src/el_script.cpp
    third_party/litehtml/src/el_space.cpp
    third_party/litehtml/src/el_style.cpp
    third_party/litehtml/src/el_table.cpp
    third_party/litehtml/src/el_td.cpp
    third_party/litehtml/src/el_text.cpp
    third_party/litehtml/src/el_title.cpp
    third_party/litehtml/src/el_tr.cpp
    third_party/litehtml/src/encodings.cpp
    third_party/litehtml/src/flex_item.cpp
    third_party/litehtml/src/flex_line.cpp
    third_party/litehtml/src/formatting_context.cpp
    third_party/litehtml/src/gradient.cpp
    third_party/litehtml/src/html.cpp
    third_party/litehtml/src/html_microsyntaxes.cpp
    third_party/litehtml/src/html_tag.cpp
    third_party/litehtml/src/iterators.cpp
    third_party/litehtml/src/line_box.cpp
    third_party/litehtml/src/media_query.cpp
    third_party/litehtml/src/num_cvt.cpp
    third_party/litehtml/src/render_block.cpp
    third_party/litehtml/src/render_block_context.cpp
    third_party/litehtml/src/render_flex.cpp
    third_party/litehtml/src/render_image.cpp
    third_party/litehtml/src/render_inline_context.cpp
    third_party/litehtml/src/render_item.cpp
    third_party/litehtml/src/render_table.cpp
    third_party/litehtml/src/render_text.cpp
    third_party/litehtml/src/string_id.cpp
    third_party/litehtml/src/strtod.cpp
    third_party/litehtml/src/style.cpp
    third_party/litehtml/src/stylesheet.cpp
    third_party/litehtml/src/table.cpp
    third_party/litehtml/src/url.cpp
    third_party/litehtml/src/url_path.cpp
    third_party/litehtml/src/utf8_strings.cpp
    third_party/litehtml/src/web_color.cpp
)

set(CORE_GUMBO_SOURCES
    third_party/litehtml/src/gumbo/src/attribute.c
    third_party/litehtml/src/gumbo/src/char_ref.c
    third_party/litehtml/src/gumbo/src/char_ref_gperf.c
    third_party/litehtml/src/gumbo/src/error.c
    third_party/litehtml/src/gumbo/src/parser.c
    third_party/litehtml/src/gumbo/src/string_buffer.c
    third_party/litehtml/src/gumbo/src/string_piece.c
    third_party/litehtml/src/gumbo/src/tag.c
    third_party/litehtml/src/gumbo/src/tokenizer.c
    third_party/litehtml/src/gumbo/src/utf8.c
    third_party/litehtml/src/gumbo/src/util.c
    third_party/litehtml/src/gumbo/src/vector.c
)

# MML2SVG（B6 退役、B7 物理删除）：TU 深度 Windows（Windows.h/Shlobj.h/w2a/a2w/
# 字体目录枚举），唯一消费方 tools_win.cpp 随旧壳簇一并退役；源集保持清空，无消费方。
set(CORE_MML2SVG_SOURCES "")

add_library(core STATIC
    ${CORE_BOOK_SOURCES}
    ${CORE_LITEHTML_SOURCES}
    ${CORE_GUMBO_SOURCES}
    ${CORE_MML2SVG_SOURCES}
)

source_group("Book" FILES ${CORE_BOOK_SOURCES})
source_group("litehtml" FILES ${CORE_LITEHTML_SOURCES})
source_group("third_party/litehtml/gumbo" FILES ${CORE_GUMBO_SOURCES})
source_group("MML2SVG" FILES ${CORE_MML2SVG_SOURCES})

# 包含目录对齐 litehtml.vcxproj：src/gumbo/visualc/include、src/gumbo/src、include/litehtml、include
# 以及 SimpleReader.vcxproj 引用的 Book / ReadingRecorder / MML2SVG 目录
target_include_directories(core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include/litehtml
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
        ${CMAKE_CURRENT_SOURCE_DIR}/src/MML2SVG
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/src/gumbo/src
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/src/gumbo/visualc/include
        ${STB_INCLUDE_DIR}
)

# src/Book/litehtml 源码用到的第三方库统一挂在 core 上（PUBLIC），app_wx 经传递自动获得。
# platform（batch14）：src/Book/TextUtil.h 经 plat:: 做 UTF/代码页转换与文件路径边界，
# core 的所有消费方（app_wx/tests）经此传递获得 platform 库与 Platform.h 头路径。
target_link_libraries(core
    PUBLIC
        platform
        miniz::miniz
        tinyxml2::tinyxml2
        lunasvg::lunasvg
        Freetype::Freetype
        BLAKE3::blake3
        libcmark-gfm
        libcmark-gfm-extensions
        Boost::boost
        ${SR_SQLITE_TARGET}
)

# vcxproj 语言标准：Book/SimpleReader=stdcpp20，litehtml/MML2SVG/ReadingRecorder=stdcpp17。
# 合并进单个 core 后统一用 C++20（C++20 向上兼容 C++17；见 BUILD-CMAKE.md 已知差异）
target_compile_features(core PUBLIC cxx_std_20)
set_target_properties(core PROPERTIES C_STANDARD 11)

# Linux：内嵌 gumbo 源码用 MSVC 专属 _stricmp/_strnicmp（litehtml.vcxproj 时代遗留）。
# 源码零改动，编译期宏重定向到 POSIX strcasecmp/strncasecmp（CMake 层可解）。
if(NOT WIN32)
    target_compile_definitions(core PRIVATE
        _stricmp=strcasecmp
        _strnicmp=strncasecmp
    )
endif()

# ---------------------------------------------------------------------------
# recorder 静态库 = ReadingRecorder.vcxproj（C++17，依赖 sqlite3）
# batch15：ReadingRecorder.cpp 的 windows.h 浅依赖已去除（sqlite3_open16 改
# u16string、REC_DEBUG 改 std::getenv，见批13 失败清单闭环），目标两平台全量编译。
# ---------------------------------------------------------------------------
add_library(recorder STATIC
    src/ReadingRecorder/ReadingRecorder.cpp
    src/SimpleReader/StatsModel.cpp
)
target_include_directories(recorder
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src/ReadingRecorder
        ${CMAKE_CURRENT_SOURCE_DIR}/src/SimpleReader
)
target_link_libraries(recorder
    PUBLIC
        ${SR_SQLITE_TARGET}
)
# std::localtime 弃用告警在 MSVC 下静默（POSIX 下该宏忽略）；统计聚合在 UI 线程执行。
target_compile_definitions(recorder PUBLIC _CRT_SECURE_NO_WARNINGS)
target_compile_features(recorder PUBLIC cxx_std_17)
set(SR_RECORDER_TARGET recorder)

# ---------------------------------------------------------------------------
# sr_js —— EPUB 章节 JS 执行引擎（quickjs-ng 沙箱）
# JsEngine：runtime/context + 看门狗/内存墙/异常转译（无 IO/网络绑定）
# JsDomBindings：litehtml DOM 的 document/element/style/事件/定时器/console 适配
# ---------------------------------------------------------------------------
if(SIMPLEADER_JS_ENABLED)
    add_library(sr_js STATIC
        src/jsproto/src/js_engine.cpp
        src/jsproto/src/js_bindings.cpp
        src/jsproto/src/mini_dom.cpp
        src/jsproto/src/dom_html.cpp
        src/js/JsChapter.cpp
    )
    target_include_directories(sr_js
        PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/src/js
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/jsproto/src
    )
    target_link_libraries(sr_js PUBLIC qjs)
    target_compile_features(sr_js PUBLIC cxx_std_20)
endif()

# ---------------------------------------------------------------------------
# app_wx —— 唯一主壳（Windows: wxMSW + D2D 渲染；Linux: wxGTK3 + 软件后端）
# 注：退役 Win32 壳 app_win（SIMPLEADER_BUILD_WIN32）已删除——main.cpp/main.h/
#     MainWindow.cpp/.h 同批移除，wx 壳为唯一入口（E10 完成）。
# ---------------------------------------------------------------------------
option(SIMPLEADER_BUILD_WX "构建 wxWidgets UI 壳 app_wx（唯一主壳）" ON)

if(SIMPLEADER_BUILD_WX)
    # Windows：vcpkg wxwidgets 提供 wxWidgetsConfig.cmake（wx::core/wx::base）；
    # Linux：apt libwxgtk3.2-dev 无 CONFIG → FindwxWidgets 模块（wx-config 探测），
    # 库列表经 SR_WX_LIBS 传入 target_link_libraries。
    if(WIN32)
        find_package(wxWidgets CONFIG QUIET COMPONENTS core base)
        if(NOT wxWidgets_FOUND)
            message(FATAL_ERROR
                "app_wx 是唯一主壳，需要 wxWidgets（Windows: vcpkg wxwidgets / wxMSW；"
                "Linux: apt install libwxgtk3.2-dev）。请安装后重新配置。")
        endif()
        # 标签栏为 wxNotebook（core），未使用 wxAuiNotebook/aui，无需链接 wx::aui。
        set(SR_WX_LIBS wx::core wx::base)
    else()
        find_package(wxWidgets MODULE REQUIRED COMPONENTS core base)
        set(SR_WX_LIBS ${wxWidgets_LIBRARIES})
    endif()

    # -----------------------------------------------------------------------
    # E7/B2 源集分层（03 报告迁移步骤 7 + wx 跨平台方案 §2.3）：三档清晰化——
    #   APP_WX_COMMON_SOURCES  真·可移植（零 windows.h，两平台源集都引用）；
    #   WIN32/Linux 分支        统一走便携宿主 wx_portable_host（B6 起双平台唯一
    #                           宿主；旧壳/tools_win/RenderHost 等簇 B7 物理删除）。
    # B2：Commands.cpp 升入 COMMON——命令面经 HostContract.h 中性契约（host::*）
    # 调用，便携宿主在 wx_portable_host 注册 g_host 槽位；依赖符号双平台齐备。
    # -----------------------------------------------------------------------
    set(APP_WX_COMMON_SOURCES
        src/SimpleReader/Theme.cpp
        src/SimpleReader/AppSettings.cpp
        src/SimpleReader/StatsCsv.cpp
        src/SimpleReader/AppStates.cpp
        src/SimpleReader/Timer.cpp
        src/SimpleReader/Lang.cpp
        src/SimpleReader/Commands.cpp
        src/SimpleReader/HomepageTemplate.cpp
        src/SimpleReader/FullBookSearch.cpp
        src/SimpleReader/SelectionModel.cpp
        src/SimpleReader/PaletteCatalog.cpp
        src/SimpleReader/Breadcrumbs.cpp
        src/SimpleReader/LocaleFallback.cpp
        src/SimpleReader/MathLayout.cpp
    )

    # B7：旧 Win32 壳 / 旧 D2D/DWrite 后端已物理退役出工作树（源码回溯见本批之前的
    # git 历史）；回滚源集开关一并删除。Windows 与 Linux 统一走中性宿主
    # wx_portable_host，无归档簇编入路径。

    # 双平台中性宿主源集（入口 wx_main_portable.cpp + 宿主 wx_portable_host.cpp）。
    # 渲染经 IRenderTarget/IMetrics 直连 Skia/Software 中性后端，不经过旧 D2D/DWrite/
    # GDI 上屏通道。
    set(APP_WX_PORTABLE_SOURCES
        src/ui/wx_main_portable.cpp
        src/ui/wx_portable_host.cpp
        ${APP_WX_COMMON_SOURCES}
        src/SimpleReader/tools_text.cpp
        src/render/HeadlessRenderer.cpp
    )
    if(SIMPLEADER_SKIA)
        set(APP_WX_PORTABLE_RENDER
            src/render/SkiaBackend.cpp
            src/render/SkiaMetrics.cpp
            src/render/MathRasterSkia.cpp
        )
    else()
        set(APP_WX_PORTABLE_RENDER
            src/render/SoftwareBackend.cpp
            src/render/MathRasterStub.cpp
        )
    endif()

    if(WIN32)
        # ---- 中性宿主（wx_portable_host），旧壳/旧后端退役出源集 ----
        set(APP_WX_SOURCES
            ${APP_WX_PORTABLE_SOURCES}
            ${APP_WX_PORTABLE_RENDER}
        )

        add_executable(app_wx WIN32 ${APP_WX_SOURCES})

        source_group("ui" FILES src/ui/wx_main_portable.cpp src/ui/wx_portable_host.cpp)
        source_group("render" FILES ${APP_WX_PORTABLE_RENDER})

        target_include_directories(app_wx
            PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/src/ui
                $<$<BOOL:${SIMPLEADER_SKIA}>:${SR_SKIA_SHIM_DIR}>
                ${CMAKE_CURRENT_SOURCE_DIR}/src/render
                ${CMAKE_CURRENT_SOURCE_DIR}/src/SimpleReader
                ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include
                ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
                ${CMAKE_CURRENT_SOURCE_DIR}/src/ReadingRecorder
                ${CMAKE_CURRENT_SOURCE_DIR}/src/js
                ${SR_TOMLPP_INCLUDE_DIR}
                ${STB_INCLUDE_DIR}
        )
        target_compile_features(app_wx PRIVATE cxx_std_20)

        if(SIMPLEADER_SKIA)
            target_compile_definitions(app_wx PRIVATE SR_RENDER_BACKEND_SKIA=1)
        endif()

        target_link_libraries(app_wx
            PRIVATE
                core
                recorder
                ${SR_WX_LIBS}
                $<$<BOOL:${SIMPLEADER_SKIA}>:unofficial::skia::skia>
        )

        # DPI 感知（构建层，源码零平台特定调用）：以含 PerMonitorV2 的应用清单
        # 替代 VS 链接器默认生成清单（默认清单无 dpiAware 条目 → 进程 DPI 未感知，
        # DWM 对客户区位图整体拉伸，菜单/状态栏/文档文字发虚，仅 DWM 原生标题栏清晰）。
        # 清单同时保留 Common-Controls v6 依赖、asInvoker 与 supportedOS 声明，
        # 内容见 src/ui/res/app.manifest；Linux 分支不参与。
        target_link_options(app_wx PRIVATE
            "/MANIFEST:EMBED"
            "/MANIFESTINPUT:${CMAKE_CURRENT_SOURCE_DIR}/src/ui/res/app.manifest"
        )

        # 运行时部署（lang 语言包 + pdfium.dll + 依赖第三方 DLL）
        # batch31（用户要求）：vcpkg classic 模式无自动 DLL 部署——miniz.dll 只装在
        # x64-windows triplet 而主链接 triplet 为 x64-windows-rel，此前手工 PATH 绕过；
        # 现按已安装 triplet 顺序（主 triplet 优先、x64-windows 兜底）把全部运行时
        # DLL 拷进输出目录：同名 DLL 先入为主不覆盖（保证 rel 版本胜出）。
        # 注意：GLOB 在 configure 期展开，vcpkg 后装新端口需重新 configure。
        set(SR_DLL_DEPLOY "")
        if(NOT VCPKG_INSTALLED_DIR AND CMAKE_TOOLCHAIN_FILE MATCHES "vcpkg.cmake")
            # 兜底：vcpkg.cmake = <vcpkg>/scripts/buildsystems/vcpkg.cmake
            get_filename_component(_sr_vcpkg_root "${CMAKE_TOOLCHAIN_FILE}" DIRECTORY)
            get_filename_component(_sr_vcpkg_root "${_sr_vcpkg_root}/../.." ABSOLUTE)
            set(VCPKG_INSTALLED_DIR "${_sr_vcpkg_root}/installed")
        endif()
        foreach(_t ${VCPKG_TARGET_TRIPLET} x64-windows)
            set(_bin "${VCPKG_INSTALLED_DIR}/${_t}/bin")
            if(EXISTS "${_bin}")
                file(GLOB _dls "${_bin}/*.dll")
                foreach(_dll ${_dls})
                    get_filename_component(_n "${_dll}" NAME)
                    if(NOT _n IN_LIST SR_DLL_DEPLOY_NAMES)
                        list(APPEND SR_DLL_DEPLOY_NAMES "${_n}")
                        list(APPEND SR_DLL_DEPLOY "${_dll}")
                    endif()
                endforeach()
            endif()
        endforeach()
        set(SR_DLL_CMDS)
        foreach(_dll ${SR_DLL_DEPLOY})
            list(APPEND SR_DLL_CMDS
                COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_dll}"
                        $<TARGET_FILE_DIR:app_wx>)
        endforeach()
        add_custom_command(TARGET app_wx POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                    ${CMAKE_CURRENT_SOURCE_DIR}/lang
                    $<TARGET_FILE_DIR:app_wx>/lang
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                    ${CMAKE_CURRENT_SOURCE_DIR}/res
                    $<TARGET_FILE_DIR:app_wx>/res
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/pdfium/pdfium.dll
                    $<TARGET_FILE_DIR:app_wx>
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    ${CMAKE_CURRENT_SOURCE_DIR}/src/ui/res/app.ico
                    $<TARGET_FILE_DIR:app_wx>
            ${SR_DLL_CMDS}
            COMMENT "Deploy lang packs + res + pdfium.dll + app.ico + vcpkg runtime DLLs (app_wx)"
        )
    else()
        # Linux / macOS：与 Windows 同源中性宿主（wx_portable_host）+ 光栅后端，
        # 无 HWND / D2D / GDI+。B6 起双平台共用 APP_WX_PORTABLE_SOURCES 源集。
        # B2：Commands.cpp 随 COMMON 源集双份共享（经 HostContract 中性契约）。
        # batch26：SIMPLEADER_BACKEND=skia 时 Linux 光栅后端切 SkiaBackend+SkiaMetrics
        #（SoftwareBackend.h → 生成转发头 shim，src/ui/** 源码零改动切后端）。
        set(APP_WX_SOURCES
            ${APP_WX_PORTABLE_SOURCES}
            ${APP_WX_PORTABLE_RENDER}
        )

        add_executable(app_wx ${APP_WX_SOURCES})

        # skia 模式转发头：生成目录优先于 src/render/，使 src/ui/wx_portable_host.cpp 的
        # #include "SoftwareBackend.h" 落到 shim（SoftwareRenderTarget = SkiaRenderTarget）
        set(SR_SKIA_SHIM_DIR ${CMAKE_CURRENT_BINARY_DIR}/skia_shim)
        if(SIMPLEADER_SKIA)
            file(MAKE_DIRECTORY ${SR_SKIA_SHIM_DIR})
            file(WRITE "${SR_SKIA_SHIM_DIR}/SoftwareBackend.h" "\
// 生成头（CMake configure 产物，SIMPLEADER_BACKEND=skia）：SoftwareBackend.h 转发到
// SkiaBackend.h，SoftwareRenderTarget 别名 SkiaRenderTarget（src/ui/** 源码零改动切后端）。
#pragma once
#include \"SkiaBackend.h\"
namespace render {
using SoftwareRenderTarget = SkiaRenderTarget;
using DecodedImage = SkiaDecodedImage;
inline std::unique_ptr<IMetrics> create_software_metrics() { return create_skia_metrics(); }
inline std::unique_ptr<SoftwareRenderTarget> create_software_target(int w, int h) {
    return create_skia_target(w, h);
}
} // namespace render
")
        endif()

        target_include_directories(app_wx
            PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/src/ui
                ${SR_SKIA_SHIM_DIR}
                ${CMAKE_CURRENT_SOURCE_DIR}/src/render
                ${CMAKE_CURRENT_SOURCE_DIR}/src/platform
                ${CMAKE_CURRENT_SOURCE_DIR}/src/platform/linux
                ${CMAKE_CURRENT_SOURCE_DIR}/src/SimpleReader
                ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include
                ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/src/gumbo/src
                ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
                ${CMAKE_CURRENT_SOURCE_DIR}/src/ReadingRecorder
                ${CMAKE_CURRENT_SOURCE_DIR}/src/MML2SVG
                ${CMAKE_CURRENT_SOURCE_DIR}/src/js
                ${SR_TOMLPP_INCLUDE_DIR}
                ${STB_INCLUDE_DIR}
        )
        target_compile_features(app_wx PRIVATE cxx_std_20)

        if(SIMPLEADER_SKIA)
            target_compile_definitions(app_wx PRIVATE SR_RENDER_BACKEND_SKIA=1)
            target_link_libraries(app_wx PRIVATE unofficial::skia::skia)
        endif()

        target_link_libraries(app_wx
            PRIVATE
                core
                ${SR_RECORDER_TARGET}
                platform
                ${SR_WX_LIBS}
                ${CMAKE_DL_LIBS}
        )
        # FindwxWidgets（模块模式）不提供 wx:: 目标：手动接入 include/宏/旗标
        target_include_directories(app_wx PRIVATE ${wxWidgets_INCLUDE_DIRS})
        target_compile_definitions(app_wx PRIVATE ${wxWidgets_DEFINITIONS})
        target_compile_options(app_wx PRIVATE ${wxWidgets_CXX_FLAGS})

        add_custom_command(TARGET app_wx POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                    ${CMAKE_CURRENT_SOURCE_DIR}/lang
                    $<TARGET_FILE_DIR:app_wx>/lang
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                    ${CMAKE_CURRENT_SOURCE_DIR}/res
                    $<TARGET_FILE_DIR:app_wx>/res
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    ${CMAKE_CURRENT_SOURCE_DIR}/src/ui/res/app.ico
                    $<TARGET_FILE_DIR:app_wx>
            COMMENT "Deploy lang packs + res + app.ico (app_wx portable)"
        )
    endif()

    if(SIMPLEADER_JS_ENABLED)
        target_link_libraries(app_wx PRIVATE sr_js)
        target_compile_definitions(app_wx PRIVATE SIMPLEADER_HAS_JS=1)
    endif()
endif()

# ---------------------------------------------------------------------------
# platform 适配层（E7 跨平台，见 docs/cross-platform-plan.md 步骤 1）
# UTF 转换为纯标准实现；win32/linux 后端按平台各留一份（各自整文件被条件编译隔离）
# ---------------------------------------------------------------------------
# 平台后端按目标平台择一编译：PlatformWin32.cpp 内含 #error 硬拒绝非 Windows，
# 不能再无条件加入。两侧均整文件条件编译隔离，UTF 转换共用纯标准实现。
set(PLATFORM_SOURCES src/platform/utf.cpp)
if(WIN32)
    list(APPEND PLATFORM_SOURCES src/platform/win32/PlatformWin32.cpp
                                 src/platform/win32/DynamicLib_win.cpp
                                 src/platform/win32/CrashHandlerWin32.cpp)
else()
    list(APPEND PLATFORM_SOURCES src/platform/linux/PlatformLinux.cpp
                                 src/platform/linux/DynamicLib_posix.cpp
                                 src/platform/linux/CrashHandlerLinux.cpp)
endif()

add_library(platform STATIC ${PLATFORM_SOURCES})
target_include_directories(platform PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src/platform)
target_compile_features(platform PUBLIC cxx_std_20)
# 崩溃 meta 静态字段编译期注入（版本/哈希/构建类型；构建时间取 __DATE__/__TIME__）。
target_compile_definitions(platform PUBLIC
    SR_APP_VERSION="${PROJECT_VERSION}"
    SR_GIT_HASH="${SR_GIT_HASH}"
    SR_BUILD_TYPE="$<CONFIG>")
# batch14：platform 自身实现用到 winmm（timeSetEvent/TimeKillEvent，精确定时器），
# 声明在 platform 接口上——任何拉入 PlatformWin32.obj 的消费方（含经 core 传递的
# test_headless_render/test_formats_and_render）自动获得 winmm，不再依赖各 exe 手动补链。
if(WIN32)
    target_link_libraries(platform PUBLIC winmm dbghelp)
endif()

# 平台层单测 + 安全/边界回归测试：接入 CTest 并随默认构建一起编译，
# 保证修过的安全边界不会被后续改动悄悄回退。
enable_testing()
add_executable(test_utf src/tests/test_utf.cpp)
target_link_libraries(test_utf PRIVATE platform)
add_test(NAME utf COMMAND test_utf)

# batch23：设置持久化 TOML 引擎回归（全 section 写→读 roundtrip + INI→TOML 迁移）
# AppSettings.cpp 直接编进测试目标；SR_SETTINGS_DIR 环境变量隔离测试配置目录。
# B7：plat 适配层（config_dir/fopen_utf8/read_legacy_ini 等）随 platform 链入。
add_executable(test_settings_toml
    src/tests/test_settings_toml.cpp
    src/SimpleReader/AppSettings.cpp
    src/SimpleReader/StatsCsv.cpp
)
target_include_directories(test_settings_toml PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/SimpleReader
    ${CMAKE_CURRENT_SOURCE_DIR}/src/platform
    ${SR_TOMLPP_INCLUDE_DIR}
)
target_link_libraries(test_settings_toml PRIVATE platform)
target_compile_features(test_settings_toml PRIVATE cxx_std_20)
add_test(NAME settings_toml COMMAND test_settings_toml)

# KaTeX 批：MathML → TeX 最小子集转换器回归（纯标准库，无外部依赖）。
add_executable(test_mathml_to_tex
    src/tests/test_mathml_to_tex.cpp
    src/SimpleReader/MathMlToTex.cpp
)
target_include_directories(test_mathml_to_tex PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/SimpleReader
)
target_compile_features(test_mathml_to_tex PRIVATE cxx_std_20)
add_test(NAME mathml_to_tex COMMAND test_mathml_to_tex)

# A5-4：EPUB 字体混淆（IDPF/Adobe）XOR 解密回归（头文件纯算法，无外部依赖）。
add_executable(test_font_obfuscation
    src/tests/test_font_obfuscation.cpp
)
target_include_directories(test_font_obfuscation PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
)
target_compile_features(test_font_obfuscation PRIVATE cxx_std_20)
add_test(NAME font_obfuscation COMMAND test_font_obfuscation)

# A5-5：video/audio/iframe 降级占位回归（头文件纯算法，无外部依赖）。
add_executable(test_media_fallback
    src/tests/test_media_fallback.cpp
)
target_include_directories(test_media_fallback PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/SimpleReader
)
target_compile_features(test_media_fallback PRIVATE cxx_std_20)
add_test(NAME media_fallback COMMAND test_media_fallback)

# UIUX2：首页模板渲染回归（占位符注入 + 缺失/损坏回退 + 人话时长格式化）。
add_executable(test_homepage_template
    src/tests/test_homepage_template.cpp
    src/SimpleReader/HomepageTemplate.cpp
)
target_include_directories(test_homepage_template PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/SimpleReader
)
target_compile_features(test_homepage_template PRIVATE cxx_std_20)
add_test(NAME homepage_template COMMAND test_homepage_template)

# A1-1：全书搜索中性引擎回归（多章/多书/空查询/无命中/超长章/取消/上限/大小写）。
add_executable(test_fullbook_search
    src/tests/test_fullbook_search.cpp
    src/SimpleReader/FullBookSearch.cpp
)
target_include_directories(test_fullbook_search PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/SimpleReader
)
target_compile_features(test_fullbook_search PRIVATE cxx_std_20)
add_test(NAME fullbook_search COMMAND test_fullbook_search)

# L1-b：选区/链接导航中性模型回归（坐标换算/归一化/相交裁剪/链接分类/跨节点拼接）。
add_executable(test_selection_model
    src/tests/test_selection_model.cpp
    src/SimpleReader/SelectionModel.cpp
)
target_include_directories(test_selection_model PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/SimpleReader
)
target_compile_features(test_selection_model PRIVATE cxx_std_20)
add_test(NAME selection_model COMMAND test_selection_model)

# A1-2：命令面板中性目录回归（空查询全列 / 子串命中 / 无命中 / 目录完整性）。
add_executable(test_palette_catalog
    src/tests/test_palette_catalog.cpp
    src/SimpleReader/PaletteCatalog.cpp
)
target_include_directories(test_palette_catalog PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/SimpleReader
)
target_compile_features(test_palette_catalog PRIVATE cxx_std_20)
add_test(NAME palette_catalog COMMAND test_palette_catalog)

# 可观测性批：环形面包屑回归（容量 64 / 超量丢弃最旧 / 顺序 / 清空）。
add_executable(test_breadcrumbs
    src/tests/test_breadcrumbs.cpp
    src/SimpleReader/Breadcrumbs.cpp
)
target_include_directories(test_breadcrumbs PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/SimpleReader
)
target_compile_features(test_breadcrumbs PRIVATE cxx_std_20)
add_test(NAME breadcrumbs COMMAND test_breadcrumbs)

# Locale 回退：启动期默认 locale 不可用时依次回退 C.UTF-8 / C.utf8 / C 的中性选择回归。
add_executable(test_locale_fallback
    src/tests/test_locale_fallback.cpp
    src/SimpleReader/LocaleFallback.cpp
)
target_include_directories(test_locale_fallback PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/SimpleReader
)
target_compile_features(test_locale_fallback PRIVATE cxx_std_20)
add_test(NAME locale_fallback COMMAND test_locale_fallback)

# N4：ReadingRecorder 记录库迁移回归（Settings.db→TOML 九开关读出 / Time.db
# v1→v2 结构迁移 / 孤儿快照保护 / 索引补齐 / 新装初始化 / 记录往返）。
add_executable(test_recorder_migration
    src/tests/test_recorder_migration.cpp)
target_include_directories(test_recorder_migration PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/ReadingRecorder
    ${CMAKE_CURRENT_SOURCE_DIR}/src/platform)
target_link_libraries(test_recorder_migration PRIVATE recorder ${SR_SQLITE_TARGET})
target_compile_features(test_recorder_migration PRIVATE cxx_std_20)
add_test(NAME recorder_migration COMMAND test_recorder_migration)

# ---------------------------------------------------------------------------
# 以下三个回归目标暂留 WIN32 门控（B7 后 TextUtil.h/Book 层已无 Win32 头与守卫，
# 但测试体自身的 Linux 基线尚未逐个验证；编译验证由 app_wx portable 目标承担，
# 下一批按 Linux 基线逐个放开）：
#   test_hardening          src/tests/test_hardening.cpp
#   test_headless_render    TXTBook + SoftwareBackend + HeadlessRenderer
#   test_formats_and_render TXT/Html/MOBI/CHM/CBR/PDFBook + Theme.h
# ---------------------------------------------------------------------------
if(WIN32)
add_executable(test_hardening src/tests/test_hardening.cpp)
target_include_directories(test_hardening PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/Book)
target_compile_features(test_hardening PRIVATE cxx_std_20)
add_test(NAME hardening COMMAND test_hardening)

# DebtS2 语料复验驱动（非 CTest 目标；手动 `debt_s2_probe <testdata> <out>` 跑证据）
add_executable(debt_s2_probe src/tests/debt_s2_probe.cpp)
target_include_directories(debt_s2_probe PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/Book)
target_link_libraries(debt_s2_probe PRIVATE core)
target_compile_features(debt_s2_probe PRIVATE cxx_std_20)

# ---------------------------------------------------------------------------
# 离屏渲染通道回归（render-split-plan 步骤 5）：SoftwareBackend + HeadlessRenderer。
# 基础 HTML→PPM/PNG 出图 + 像素断言，testdata/_t3.html 黄金样本（argv[1] 传入），
# TXTBook 章节与三配色变体。产物保留在 <cwd>/test-output/（SR_TEST_OUT 可覆盖）。
# ---------------------------------------------------------------------------
add_executable(test_headless_render
    src/tests/test_headless_render.cpp
    src/render/SoftwareBackend.cpp
    src/render/HeadlessRenderer.cpp
    src/SimpleReader/MathLayout.cpp
)
target_include_directories(test_headless_render PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/SimpleReader
    ${STB_INCLUDE_DIR}                     # SoftwareBackend 的 stb_image_write
)
target_link_libraries(test_headless_render PRIVATE core)   # core PUBLIC 传递 Freetype（ft2build.h）
target_compile_features(test_headless_render PRIVATE cxx_std_20)
add_test(NAME headless_render COMMAND test_headless_render
         ${CMAKE_CURRENT_SOURCE_DIR}/testdata)

# ---------------------------------------------------------------------------
# 多格式书籍 + 渲染集成回归：fixture 驱动（sample.txt/html/mobi/chm/cbr/djvu/pdf，
# 目录由 argv[1] / SR_TEST_FIXTURES 指定，默认 <temp>/sr_test_fixtures）。
# fixture 缺失的分区打印 [SKIP] 跳过，存在的分区照常断言；产物在 test-output/。
# ---------------------------------------------------------------------------
add_executable(test_formats_and_render
    src/tests/test_formats_and_render.cpp
    src/render/SoftwareBackend.cpp
    src/render/HeadlessRenderer.cpp
    src/SimpleReader/Theme.cpp
    src/SimpleReader/MathLayout.cpp
)
target_include_directories(test_formats_and_render PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/SimpleReader   # AppSettings.h / Theme.h / Constants.h
    ${CMAKE_CURRENT_SOURCE_DIR}/src/platform       # Platform.h（test 引用的跨平台工具头）
    ${STB_INCLUDE_DIR}
)
target_link_libraries(test_formats_and_render PRIVATE core)
target_compile_features(test_formats_and_render PRIVATE cxx_std_20)
add_test(NAME formats_and_render COMMAND test_formats_and_render
         ${CMAKE_CURRENT_SOURCE_DIR}/testdata/fixtures)
endif()  # WIN32：Windows 专属回归目标

# ---------------------------------------------------------------------------
# batch26（步骤 5 阶段 A）：Skia 后端对照测试——原语直测 + HTML 通道（HeadlessRenderer
# 经 HeadlessBackend::Skia）与 test_headless_render 的 53 项检查对齐，产物 PNG 供
# 与 SoftwareBackend 输出对照（允许合理差异：AA/字距）。SIMPLEADER_BACKEND=skia
# 时随默认构建接入 CTest；=software（回滚）时不编译。
# ---------------------------------------------------------------------------
if(SIMPLEADER_SKIA)
add_executable(test_skia_render
    src/tests/test_skia_render.cpp
    src/render/SkiaBackend.cpp
    src/render/SkiaMetrics.cpp
    src/render/HeadlessRenderer.cpp
    src/SimpleReader/MathLayout.cpp
    src/render/MathRasterSkia.cpp
)
target_include_directories(test_skia_render PRIVATE
    ${SR_SKIA_SHIM_DIR}                    # SoftwareBackend.h → SkiaBackend.h 转发（必须先于 src/render/）
    ${CMAKE_CURRENT_SOURCE_DIR}/src/render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/SimpleReader
    ${STB_INCLUDE_DIR}                     # SkiaBackend 的 stb_image(_write)
)
target_compile_definitions(test_skia_render PRIVATE SR_RENDER_BACKEND_SKIA=1)
target_link_libraries(test_skia_render PRIVATE core unofficial::skia::skia)
target_compile_features(test_skia_render PRIVATE cxx_std_20)
add_test(NAME skia_render COMMAND test_skia_render
         ${CMAKE_CURRENT_SOURCE_DIR}/testdata)
endif()  # SIMPLEADER_SKIA：test_skia_render（skia 后端对照）

# Math 批：自有子集栅格化回归（MathLayout 中性层 + Skia 离屏 PNG）。
# 仅 Skia 后端编入；Software 后端下调级文本路径由 MathLayout 单测口径覆盖。
if(SIMPLEADER_SKIA)
add_executable(test_math_raster
    src/tests/test_math_raster.cpp
    src/SimpleReader/MathLayout.cpp
    src/render/MathRasterSkia.cpp
    src/render/stb_write_impl.cpp
    src/render/SkiaMetrics.cpp
)
target_include_directories(test_math_raster PRIVATE
    ${SR_SKIA_SHIM_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/src/SimpleReader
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

# jsproto 原型回归（DOM/样式/事件/定时器/看门狗/内存墙/console 7 组用例）
# 与主项目 sr_js 同一 quickjs-ng 依赖，保证引擎行为基线不回退。
if(SIMPLEADER_JS_ENABLED AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/src/jsproto/src/js_bindings.cpp)
    add_executable(test_jsproto
        src/jsproto/src/main.cpp
        src/jsproto/src/mini_dom.cpp
        src/jsproto/src/dom_html.cpp
        src/jsproto/src/js_engine.cpp
        src/jsproto/src/js_bindings.cpp
    )
    target_include_directories(test_jsproto PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/jsproto/src)
    target_link_libraries(test_jsproto PRIVATE qjs)
    target_compile_features(test_jsproto PRIVATE cxx_std_20)
    add_test(NAME jsproto COMMAND test_jsproto ${CMAKE_CURRENT_SOURCE_DIR}/src/jsproto/tests)
endif()

# 主项目 JS 章节接入回归（真实执行、DOM 回写、保真序列化、看门狗）
if(SIMPLEADER_JS_ENABLED)
    add_executable(test_js_chapter src/tests/test_js_chapter.cpp)
    target_link_libraries(test_js_chapter PRIVATE sr_js)
    target_compile_features(test_js_chapter PRIVATE cxx_std_20)
    add_test(NAME js_chapter COMMAND test_js_chapter)
endif()

# ---------------------------------------------------------------------------
# P2 性能基线探针（离线，不注册进 CTest）：五格式打开/首屏/滚动帧时序 + 内存。
# 渲染后端随 SIMPLEADER_SKIA 条件选择（与 app_wx 同源），不占用回归用例计数。
# ---------------------------------------------------------------------------
add_executable(test_perf_baseline
    src/tests/test_perf_baseline.cpp
    src/SimpleReader/Theme.cpp
)
target_include_directories(test_perf_baseline PRIVATE
    ${SR_SKIA_SHIM_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/src/render
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    ${CMAKE_CURRENT_SOURCE_DIR}/src/SimpleReader
    ${CMAKE_CURRENT_SOURCE_DIR}/src/platform
    ${STB_INCLUDE_DIR}
)
if(SIMPLEADER_SKIA)
    target_sources(test_perf_baseline PRIVATE
        src/render/SkiaBackend.cpp
        src/render/SkiaMetrics.cpp
    )
    target_compile_definitions(test_perf_baseline PRIVATE SR_RENDER_BACKEND_SKIA=1)
    target_link_libraries(test_perf_baseline PRIVATE core unofficial::skia::skia)
else()
    target_sources(test_perf_baseline PRIVATE src/render/SoftwareBackend.cpp)
    target_link_libraries(test_perf_baseline PRIVATE core)
endif()
target_compile_features(test_perf_baseline PRIVATE cxx_std_20)
if(WIN32)
    target_link_libraries(test_perf_baseline PRIVATE psapi)
endif()

# 注：toml++ 引擎回归由上方 test_settings_toml 覆盖（真实读写路径）；
# 原根目录独立试验件 CMakeLists_tomltest.txt/test_tomlpp.cpp 为 toml++ v2 时代
# 遗留（对 v3.4.0 已无法编译），已随本次结构收敛移除。


