// ============================================================
// vertical_mapping.h —— 竖排命中/列几何的单一真源
//
// 竖排的「第几列、列内第几个字」不做第二套网格估算，一律在**缓存的 layout
// 字形表**上查：绘制、命中、选区、查找跳转共用同一份 geometry，才不会出现
// 「看得见、摸不着」（SIMP-19 §C1 那类坐标漂移的同族问题）。
//
// 2026-12-21 修正：本模块**不再接受一份独立的 Metrics**。旧接口把字号/列距/
// 右原点第二次抄进来，与 layout_vertical 的入参各存一份，真机上因此出现
// 「绘制列距 37.4 px、命中列距约 30 px、右侧 14% 点击全落到第 0 列」。
// 现在列区间直接读 layout.columns[i].x，列内字形区间直接读相邻字形的 y，
// 只有 layout 一份来源。
//
// 依赖方向：只依赖 render::reading::VerticalLayout（同层），不碰 App / wx。
// 视图接口（如 SIMP-22 的 ReadingView）应调用本模块，而不是自己再算一遍。
// ============================================================
#pragma once

#include "ReadingLayout.h"

#include <cstddef>

namespace vertical {

// 命中结果。column/glyph 是 layout 内的下标（column 0 = 最右列），
// source_offset 是该字在源 UTF-8 文本里的字节偏移（与选区/查找同一坐标）。
struct Hit {
    bool found = false;
    int column = -1;
    int glyph = -1;
    std::size_t source_offset = 0;
    float column_left = 0.0f;    // 命中列左缘 doc x（= layout 里该列的 x）
    float glyph_top = 0.0f;      // 命中字形顶部 doc y（含 dy 调整）
    float glyph_advance = 0.0f;  // 命中字形纵向占位（DIP，由相邻字形 y 差给出）
};

// doc x → 列下标：用 layout 里每列的真实 [x, x+列宽) 区间判定，
// 落在列间距/列外时取最近列（与横排「点行间取最近行」同语义）。
// layout 为空时返回 -1。
int column_at(const reading::VerticalLayout& layout, float doc_x);

// 列下标 → 列左缘 doc x。索引越界返回 NaN（调用方必须判，别静默当 0 列）。
float column_left(const reading::VerticalLayout& layout, int column_index);

// 列内 doc y → 字形下标：区间由相邻字形的 (y+dy) 差给出，末字形按上一格步进外推。
// 越界钳制：高于首字取 0，低于末字取末字。
int glyph_at(const reading::VerticalColumn& column, float doc_y);

// doc 坐标 → 命中字形。x 越界到列外、y 越界到列外都钳到最近的字形
//（与横排「点行间取最近行」同语义），layout 为空时 found=false。
Hit hit_test(const reading::VerticalLayout& layout, float doc_x, float doc_y);

} // namespace vertical
