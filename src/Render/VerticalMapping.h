// ============================================================
// vertical_mapping.h —— 竖排命中/列几何的单一真源
//
// 竖排的「第几列、列内第几个字」不做第二套网格估算，一律在**缓存的 layout
// 字形表**上查：绘制、命中、选区、查找跳转共用同一份 geometry，才不会出现
// 「看得见、摸不着」（SIMP-19 §C1 那类坐标漂移的同族问题）。
//
// 依赖方向：只依赖 render::reading::VerticalLayout（同层），不碰 App / wx。
// 视图接口（如 SIMP-22 的 ReadingView）应调用本模块，而不是自己再算一遍。
// ============================================================
#pragma once

#include "ReadingLayout.h"

#include <cstddef>

namespace vertical {

// 列几何参数，全部 DIP（文档 px）。必须与 layout_vertical 的入参一致：
// 两处不一致就会让命中偏移半列——所以这里不做「合理默认值」，由调用方显式填。
struct Metrics {
    float font_size;      // em 字号
    float line_height;    // 行距倍数（列内步进 = font_size * line_height）
    float col_gap;        // 列间距
    float origin_right;   // 内容右边缘 doc x（首列右缘）
    float top_pad;        // 列内顶垫

    float column_width() const { return font_size; }
    float column_pitch() const { return font_size + col_gap; }
    float step_y() const { return font_size * line_height; }
};

// 命中结果。column/glyph 是 layout 内的下标（column 0 = 最右列），
// source_offset 是该字在源 UTF-8 文本里的字节偏移（与选区/查找同一坐标）。
struct Hit {
    bool found = false;
    int column = -1;
    int glyph = -1;
    std::size_t source_offset = 0;
    float column_left = 0.0f;    // 命中列左缘 doc x
    float glyph_top = 0.0f;      // 命中字形顶部 doc y（含 dy 调整）
    float glyph_advance = 0.0f;  // 命中字形纵向占位（DIP）
};

// doc x → 列下标（越界钳制到 [0, columns-1]；layout 为空时返回 -1）。
int column_at(const reading::VerticalLayout& layout, const Metrics& m, float doc_x);

// 列下标 → 列左缘 doc x。索引越界返回 NaN（调用方必须判，别静默当 0 列）。
float column_left(const Metrics& m, int column_index);

// 列内 doc y → 字形下标（越界钳制：高于首字取 0，低于末字取末字）。
int glyph_at(const reading::VerticalColumn& column, const Metrics& m, float doc_y);

// doc 坐标 → 命中字形。x 越界钳到最近列、y 越界钳到列内最近字形
//（与横排「点行间取最近行」同语义），layout 为空时 found=false。
Hit hit_test(const reading::VerticalLayout& layout, const Metrics& m,
             float doc_x, float doc_y);

} // namespace vertical
