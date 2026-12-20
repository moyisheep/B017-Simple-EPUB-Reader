#include "VerticalMapping.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace vertical {

int column_at(const reading::VerticalLayout& layout, const Metrics& m, float doc_x)
{
    const int count = static_cast<int>(layout.columns.size());
    if (count <= 0) return -1;
    const float pitch = m.column_pitch();
    if (pitch <= 0.0f) return 0;
    // 首列右缘 = origin_right，列左缘 = origin_right - column_width - i*pitch，
    // 故「doc x 落在第 i 列的槽里」等价于 (origin_right - doc_x) ∈ [i*pitch, (i+1)*pitch)。
    const int index = static_cast<int>(std::floor((m.origin_right - doc_x) / pitch));
    return std::clamp(index, 0, count - 1);
}

float column_left(const Metrics& m, int column_index)
{
    if (column_index < 0) return std::numeric_limits<float>::quiet_NaN();
    return m.origin_right - m.column_width() - static_cast<float>(column_index) * m.column_pitch();
}

int glyph_at(const reading::VerticalColumn& column, const Metrics& m, float doc_y)
{
    const int count = static_cast<int>(column.glyphs.size());
    if (count <= 0) return -1;
    const float step = m.step_y();
    for (int i = 0; i < count; ++i) {
        const reading::VerticalGlyph& g = column.glyphs[static_cast<std::size_t>(i)];
        const float top = g.y + g.dy;
        const float advance = std::max(0.01f, g.advance_em * step);
        if (doc_y < top) return i;          // 高于本字形顶部：取本字形（最近）
        if (doc_y < top + advance) return i;
    }
    return count - 1;                       // 低于末字形：取末字
}

Hit hit_test(const reading::VerticalLayout& layout, const Metrics& m,
             float doc_x, float doc_y)
{
    Hit hit;
    const int column_index = column_at(layout, m, doc_x);
    if (column_index < 0) return hit;
    const reading::VerticalColumn& column = layout.columns[static_cast<std::size_t>(column_index)];
    const int glyph_index = glyph_at(column, m, doc_y);
    if (glyph_index < 0) return hit;
    const reading::VerticalGlyph& g = column.glyphs[static_cast<std::size_t>(glyph_index)];
    hit.found = true;
    hit.column = column_index;
    hit.glyph = glyph_index;
    hit.source_offset = g.source_offset;
    hit.column_left = column_left(m, column_index);
    hit.glyph_top = g.y + g.dy;
    hit.glyph_advance = std::max(0.01f, g.advance_em * m.step_y());
    return hit;
}

} // namespace vertical
