# htmlcore 静态库 —— litehtml HTML 渲染引擎 + gumbo HTML 解析器。
# 第三方代码极少修改，独立编译避免改 Book 代码时重编 63k 行。

set(HTMLCORE_LITEHTML_SOURCES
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
list(APPEND HTMLCORE_LITEHTML_SOURCES
    third_party/litehtml/src/control_text_layout.cpp
    third_party/litehtml/src/svg_paint.cpp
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

set(HTMLCORE_GUMBO_SOURCES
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

add_library(htmlcore STATIC
    ${HTMLCORE_LITEHTML_SOURCES}
    ${HTMLCORE_GUMBO_SOURCES}
)

source_group("litehtml" FILES ${HTMLCORE_LITEHTML_SOURCES})
source_group("third_party/litehtml/gumbo" FILES ${HTMLCORE_GUMBO_SOURCES})

# vendored 源码（litehtml / 内嵌 gumbo）保持与上游一致，不在本项目内改写；其存量
# 告警按源文件抑制（COMPILE_OPTIONS 只作用于这些 TU），自有 src/ 源码不受影响。
if(MSVC)
    set_source_files_properties(
        ${HTMLCORE_LITEHTML_SOURCES}
        ${HTMLCORE_GUMBO_SOURCES}
        PROPERTIES COMPILE_OPTIONS
        "/wd4005;/wd4100;/wd4132;/wd4189;/wd4244;/wd4245;/wd4267;/wd4306;/wd4456;/wd4505;/wd4701;/wd4702"
    )
endif()

# 包含目录对齐 litehtml.vcxproj：src/gumbo/visualc/include、src/gumbo/src、include/litehtml、include
target_include_directories(htmlcore
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/include/litehtml
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/src/gumbo/src
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/litehtml/src/gumbo/visualc/include
)

# litehtml 内部依赖 platform（UTF 转换）+ tinyxml2（CSS 解析）+ lunasvg（内联 SVG）。
# 这些是 htmlcore 的实现细节，不向下游传播（core 自行声明所需依赖）。
target_link_libraries(htmlcore
    PUBLIC
        platform
    PRIVATE
        tinyxml2::tinyxml2
        lunasvg::lunasvg
)

# vcxproj 语言标准：litehtml=stdcpp17。htmlcore 统一用 C++17（不向 core 传播 C++20）
target_compile_features(htmlcore PUBLIC cxx_std_17)

# Linux：内嵌 gumbo 源码用 MSVC 专属 _stricmp/_strnicmp（litehtml.vcxproj 时代遗留）。
# 源码零改动，编译期宏重定向到 POSIX strcasecmp/strncasecmp（CMake 层可解）。
if(NOT WIN32)
    target_compile_definitions(htmlcore PRIVATE
        _stricmp=strcasecmp
        _strnicmp=strncasecmp
    )
endif()
