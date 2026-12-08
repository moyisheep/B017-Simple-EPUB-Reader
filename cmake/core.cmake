# 由 2026-11-30 结构重组从原单文件 CMakeLists.txt 机械拆分（行为等价，目标名不变）。
# 2026-12-01 src 源码结构重组：目录/文件统一 snake_case 与职责分域（见 docs/src-layout-2026-11-30.md）。

# ---------------------------------------------------------------------------
# core 静态库 = src/Book/*.cpp + litehtml 源码（含内嵌 gumbo）+ MML2SVG 源码
# 分组沿用现有 vcxproj（litehtml.vcxproj 内嵌 gumbo；MML2SVG.vcxproj 单文件）
# ---------------------------------------------------------------------------
set(CORE_BOOK_SOURCES
    src/Book/RarUnpack.cpp
    src/Engine/stb_image_impl.cpp
    src/Engine/FontDecode.cpp
    src/Engine/FootnoteNotes.cpp
    src/Book/DjvuIw44.cpp
)

# Book 全量源集（batch14 起两平台通用：text_util.h 收敛 platform 层，调用点
# 经 os_path/fopen_utf8 边界，PDFBook 的 pdfium 加载按 _WIN32 分支 dlopen；
# M-4 时代的 WIN32 门已移除——此前失败清单见 docs/reports/batch13-linux-build.md §4）
list(APPEND CORE_BOOK_SOURCES
    src/Book/BookFactory.cpp
    src/Book/CbzBook.cpp
    src/Book/CbrBook.cpp
    src/Book/PdfBook.cpp
    src/Book/CHMBook.cpp
    src/Book/DjvuBook.cpp
    src/Book/DjvuCodec.cpp
    src/Book/EPUBBook.cpp
    src/Book/HtmlBook.cpp
    src/Book/MarkdownBook.cpp
    src/Book/MobiBook.cpp
    src/Book/TxtBook.cpp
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

# 2026-12-03 litehtml 升级至上游 master（a4df1a0，2026-12-01）：新增 CSS Grid、
# 表单控件（button/input/select/textarea…）、内联 SVG、box-decoration-break、
# mask/clipping 等源文件。上游为超集，无删除项。
list(APPEND CORE_LITEHTML_SOURCES
    third_party/litehtml/src/control_text_layout.cpp
    third_party/litehtml/src/css_grid.cpp
    third_party/litehtml/src/el_button.cpp
    third_party/litehtml/src/el_form.cpp
    third_party/litehtml/src/el_input.cpp
    third_party/litehtml/src/el_label.cpp
    third_party/litehtml/src/el_optgroup.cpp
    third_party/litehtml/src/el_option.cpp
    third_party/litehtml/src/el_select.cpp
    third_party/litehtml/src/el_svg.cpp
    third_party/litehtml/src/el_textarea.cpp
    third_party/litehtml/src/grid_placement.cpp
    third_party/litehtml/src/grid_sizing.cpp
    third_party/litehtml/src/mask.cpp
    third_party/litehtml/src/render_grid.cpp
    third_party/litehtml/src/render_multicol.cpp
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
    # 方案 C：连续滚动章节高度索引（std-only 中性模块，单测直编）
    ${CMAKE_CURRENT_SOURCE_DIR}/src/App/ScrollMetrics.cpp
    # 原生内联 SVG：lunasvg 解析 + 位图 LRU（core 已 PUBLIC 链接 lunasvg）
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Render/SvgCache.cpp
)

source_group("book" FILES ${CORE_BOOK_SOURCES})
source_group("litehtml" FILES ${CORE_LITEHTML_SOURCES})
source_group("third_party/litehtml/gumbo" FILES ${CORE_GUMBO_SOURCES})
source_group("MML2SVG" FILES ${CORE_MML2SVG_SOURCES})

# vendored 源码（litehtml / 内嵌 gumbo）保持与上游一致，不在本项目内改写；其存量
# 告警按源文件抑制（COMPILE_OPTIONS 只作用于这些 TU），自有 src/ 源码不受影响。
if(MSVC)
    set_source_files_properties(
        ${CORE_LITEHTML_SOURCES}
        ${CORE_GUMBO_SOURCES}
        PROPERTIES COMPILE_OPTIONS
        "/wd4005;/wd4100;/wd4132;/wd4189;/wd4244;/wd4245;/wd4267;/wd4306;/wd4456;/wd4505;/wd4701;/wd4702"
    )
endif()

# 包含目录对齐 litehtml.vcxproj：src/gumbo/visualc/include、src/gumbo/src、include/litehtml、include
# 以及 SimpleReader.vcxproj 引用的 book / recorder / MML2SVG 目录
target_include_directories(core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include/litehtml
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/src/gumbo/src
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/src/gumbo/visualc/include
        ${STB_INCLUDE_DIR}
)

# src/Book/litehtml 源码用到的第三方库统一挂在 core 上（PUBLIC），app_wx 经传递自动获得。
# platform（batch14）：src/Book/TextUtil.h 经 plat:: 做 UTF/代码页转换与文件路径边界，
# core 的所有消费方（app_wx/tests）经此传递获得 platform 库与 platform.h 头路径。
target_link_libraries(core
    PUBLIC
        platform
        miniz::miniz
        tinyxml2::tinyxml2
        lunasvg::lunasvg
        # FontDecode（woff/woff2 → sfnt）直接调 FreeType sfnt 表接口。
        Freetype::Freetype
        BLAKE3::blake3
        libcmark-gfm
        libcmark-gfm-extensions
        Boost::boost
        ${SR_SQLITE_TARGET}
)

# vcxproj 语言标准：Book/SimpleReader=stdcpp20，litehtml/MML2SVG/ReadingRecorder=stdcpp17。
# 合并进单个 core 后统一用 C++20（C++20 向上兼容 C++17；见 BUILD-CMAKE.md 已知差异）
target_compile_features(core PUBLIC cxx_std_17)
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
# batch15：reading_recorder.cpp 的 windows.h 浅依赖已去除（sqlite3_open16 改
# u16string、REC_DEBUG 改 std::getenv，见批13 失败清单闭环），目标两平台全量编译。
# 2026-12-01：StatsModel 随统计域归入 src/Stats（源集路径更新，目标名不变）。
# ---------------------------------------------------------------------------
add_library(recorder STATIC
    src/Book/ReadingRecorder.cpp
    src/Book/StatsModel.cpp
)
target_include_directories(recorder
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Book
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
        src/Engine/JsBrowser.cpp   # 真实 litehtml DOM + 全语言特性（旧 jsproto 已退役）
    )
    target_include_directories(sr_js
        PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/Engine
                ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/src/gumbo/src
    )
    # core 提供 litehtml 文档/元素 API（新引擎直接在真实 DOM 上执行脚本）。
    target_link_libraries(sr_js PUBLIC qjs PRIVATE core)
    # quickjs-ng 的 JS_CFUNC_DEF 等宏用 C++20 指定初始化器，只能在 C++20 下展开。
    # 该要求限定在 sr_js 内部（PRIVATE），不向 app_wx/core 传播，避免 litehtml 被抬回 C++20。
    target_compile_features(sr_js PRIVATE cxx_std_20)
endif()

# ---------------------------------------------------------------------------
# platform 适配层（E7 跨平台，见 docs/cross-platform-plan.md 步骤 1）
# UTF 转换为纯标准实现；win32/linux 后端按平台各留一份（各自整文件被条件编译隔离）
# ---------------------------------------------------------------------------
# 平台后端按目标平台择一编译：platform_win32.cpp 内含 #error 硬拒绝非 Windows，
# 不能再无条件加入。两侧均整文件条件编译隔离，UTF 转换共用纯标准实现。
set(PLATFORM_SOURCES src/Platform/Utf.cpp)
if(WIN32)
    list(APPEND PLATFORM_SOURCES src/Platform/PlatformWin32.cpp
                                 src/Platform/DynamicLibWin32.cpp
                                 src/Platform/CrashHandlerWin32.cpp)
else()
    list(APPEND PLATFORM_SOURCES src/Platform/PlatformLinux.cpp
                                 src/Platform/DynamicLibPosix.cpp
                                 src/Platform/CrashHandlerLinux.cpp)
endif()

add_library(platform STATIC ${PLATFORM_SOURCES})
target_include_directories(platform PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform)
target_compile_features(platform PUBLIC cxx_std_17)
# 崩溃 meta 静态字段编译期注入（版本/哈希/构建类型；构建时间取 __DATE__/__TIME__）。
target_compile_definitions(platform PUBLIC
    SR_APP_VERSION="${PROJECT_VERSION}"
    SR_GIT_HASH="${SR_GIT_HASH}"
    SR_BUILD_TYPE="$<CONFIG>")
# batch14：platform 自身实现用到 winmm（timeSetEvent/TimeKillEvent，精确定时器），
# 声明在 platform 接口上——任何拉入 platform_win32.obj 的消费方（含经 core 传递的
# test_headless_render/test_formats_and_render）自动获得 winmm，不再依赖各 exe 手动补链。
if(WIN32)
    target_link_libraries(platform PUBLIC winmm dbghelp)
endif()
