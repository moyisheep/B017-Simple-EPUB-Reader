#include "VerticalMapping.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace vertical {
namespace {

// 字形顶部（含 dy）。layout 里 y 已是列内 doc y。
float glyph_top_of(const reading::VerticalGlyph& g)
{
    return g.y + g.dy;
}

// 列宽：字形 x 都等于列 x，宽度取列内首个字形之外不可知，因此按「本列 x 到
// 下一列 x」的差推断——相邻列之间才是真正的槽宽（含列间距）。末列没有下一列，
// 用与它前一列的间距，再退化为 0（此时只按 x 距离取最近列）。
float column_span(const reading::VerticalLayout& layout, std::size_t index)
{
    const auto& cols = layout.columns;
    if (cols.size() < 2) return 0.0f;
    if (index + 1 < cols.size()) return cols[index].x - cols[index + 1].x;
    return cols[index - 1].x - cols[index].x;
}

} // namespace

int column_at(const reading::VerticalLayout& layout, float doc_x)
{
    const int count = static_cast<int>(layout.columns.size());
    if (count <= 0) return -1;

    int best = 0;
    float best_dist = std::numeric_limits<float>::max();
    for (int i = 0; i < count; ++i) {
        const float left = layout.columns[static_cast<std::size_t>(i)].x;
        const float span = column_span(layout, static_cast<std::size_t>(i));
        const float right = left + std::max(span, 0.0f);
        float dist = 0.0f;
        if (doc_x < left) dist = left - doc_x;
        else if (doc_x > right) dist = doc_x - right;
        if (dist < best_dist) {
            best_dist = dist;
            best = i;
            if (dist <= 0.0f) break;   // 落在本列区间内即命中
        }
    }
    return best;
}

float column_left(const reading::VerticalLayout& layout, int column_index)
{
    if (column_index < 0 || static_cast<std::size_t>(column_index) >= layout.columns.size())
        return std::numeric_limits<float>::quiet_NaN();
    return layout.columns[static_cast<std::size_t>(column_index)].x;
}

int glyph_at(const reading::VerticalColumn& column, float doc_y)
{
    const int count = static_cast<int>(column.glyphs.size());
    if (count <= 0) return -1;
    if (doc_y <= glyph_top_of(column.glyphs[0])) return 0;
    for (int i = 0; i + 1 < count; ++i) {
        const float next_top = glyph_top_of(column.glyphs[static_cast<std::size_t>(i + 1)]);
        if (doc_y < next_top) return i;
    }
    return count - 1;
}

Hit hit_test(const reading::VerticalLayout& layout, float doc_x, float doc_y)
{
    Hit hit;
    const int column_index = column_at(layout, doc_x);
    if (column_index < 0) return hit;
    const reading::VerticalColumn& column = layout.columns[static_cast<std::size_t>(column_index)];
    const int glyph_index = glyph_at(column, doc_y);
    if (glyph_index < 0) return hit;
    const reading::VerticalGlyph& g = column.glyphs[static_cast<std::size_t>(glyph_index)];
    hit.found = true;
    hit.column = column_index;
    hit.glyph = glyph_index;
    hit.source_offset = g.source_offset;
    hit.column_left = column.x;
    hit.glyph_top = glyph_top_of(g);
    // 纵向占位：与下一字形的 y 差；末字形退回本字形 advance_em 的等效步进。
    float advance = 0.0f;
    if (glyph_index + 1 < static_cast<int>(column.glyphs.size())) {
        advance = glyph_top_of(column.glyphs[static_cast<std::size_t>(glyph_index + 1)]) - hit.glyph_top;
    } else if (glyph_index > 0) {
        advance = hit.glyph_top -
                  glyph_top_of(column.glyphs[static_cast<std::size_t>(glyph_index - 1)]);
    }
    hit.glyph_advance = std::max(0.01f, advance);
    return hit;
}

} // namespace vertical
