// 竖排命中/列几何回归：列下标钳制、列内字形命中、源字节偏移（含多字节）、
// 以及「第 3 列第 5 个字」这类端到端可断言形式。零 wx / 零 Skia 依赖。
#include "../../src/Render/VerticalMapping.h"
#include "../../src/Render/ReadingLayout.h"

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace {
int g_fail = 0;
int g_pass = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); ++g_fail; }
    else ++g_pass;
}
bool near(float a, float b) { return std::fabs(a - b) < 0.01f; }

// 用真实 layout_vertical 造几何（不手写假数据：几何与绘制必须同源）。
struct Built {
    std::u32string text;
    std::vector<std::size_t> offsets;
    reading::VerticalLayout layout;
    vertical::Metrics metrics;
};

Built build(const std::string& utf8, float font_size, float line_height, float col_gap,
            float col_height) {
    Built b;
    reading::decode_utf8_offsets(utf8, b.text, b.offsets);
    const float origin_right = 400.0f;
    b.layout = reading::layout_vertical(b.text, col_height, font_size, line_height, col_gap,
                                        origin_right, true, nullptr, &b.offsets);
    b.metrics = vertical::Metrics{ font_size, line_height, col_gap, origin_right, 0.0f };
    return b;
}
} // namespace

int main()
{
    // 3 列 × 每列 5 字（15 个全角字，列高刚好 5 个步进）：验证列坐标与「第 3 列第 5 字」。
    const float fs = 20.0f;
    const float lh = 1.0f;
    const float gap = 6.0f;
    // 列高 5 步 + 一点余量，保证每列正好 5 字（第 6 字触发换列）。
    const float col_h = fs * lh * 5.0f + 4.0f;
    Built b = build("甲乙丙丁戊己庚辛壬癸子丑寅卯辰", fs, lh, gap, col_h);

    check(b.layout.columns.size() == 3, "15 glyphs at 5 per column split into 3 columns");
    check(b.layout.columns[0].glyphs.size() == 5, "first column holds exactly 5 glyphs");
    check(b.metrics.column_pitch() == fs + gap, "column pitch = font_size + col_gap");
    check(near(b.metrics.step_y(), fs * lh), "column step = font_size * line_height");

    // ---- 1. 列下标：x 落在第 i 列槽内 → i；越界钳制到首/末列 ----
    {
        const float pitch = b.metrics.column_pitch();
        const float right = b.metrics.origin_right;
        // 第 1 列槽 = [right - pitch, right)
        check(vertical::column_at(b.layout, b.metrics, right - 1.0f) == 0,
              "x inside first column slot maps to column 0");
        check(vertical::column_at(b.layout, b.metrics, right - pitch - 1.0f) == 1,
              "x inside second column slot maps to column 1");
        check(vertical::column_at(b.layout, b.metrics, right - 2.0f * pitch - 1.0f) == 2,
              "x inside third column slot maps to column 2");
        // 越界：右侧外 → 0；左侧外 → 末列（钳制，不返回 -1）
        check(vertical::column_at(b.layout, b.metrics, right + 500.0f) == 0,
              "x beyond the right edge clamps to column 0");
        check(vertical::column_at(b.layout, b.metrics, -5000.0f) == 2,
              "x beyond the left edge clamps to last column");
        // 列左缘公式与列回调一致
        check(near(vertical::column_left(b.metrics, 2),
                   b.layout.columns[2].x),
              "column_left matches layout column x");
        check(std::isnan(vertical::column_left(b.metrics, -1)),
              "negative column index yields NaN (not silent 0)");
    }

    // ---- 2. 列内字形：y 落在第 k 个字形区间 → k；越界取最近 ----
    {
        const reading::VerticalColumn& col = b.layout.columns[0];
        for (int k = 0; k < 5; ++k) {
            const reading::VerticalGlyph& g = col.glyphs[static_cast<std::size_t>(k)];
            const float mid = g.y + g.dy + 0.5f * g.advance_em * b.metrics.step_y();
            if (vertical::glyph_at(col, b.metrics, mid) != k) {
                check(false, "y at glyph mid maps to that glyph index");
            }
        }
        check(vertical::glyph_at(col, b.metrics, -100.0f) == 0,
              "y above first glyph clamps to glyph 0");
        check(vertical::glyph_at(col, b.metrics, 100000.0f) == 4,
              "y below last glyph clamps to last glyph");
    }

    // ---- 3. 端到端：第 3 列第 5 个字命中的就是那个字（source_offset 对齐） ----
    {
        const reading::VerticalColumn& col = b.layout.columns[2];
        const reading::VerticalGlyph& want = col.glyphs[4];
        const float mid_x = vertical::column_left(b.metrics, 2) + 0.5f * b.metrics.column_width();
        const float mid_y = want.y + want.dy + 0.5f * want.advance_em * b.metrics.step_y();
        const vertical::Hit hit = vertical::hit_test(b.layout, b.metrics, mid_x, mid_y);
        check(hit.found && hit.column == 2 && hit.glyph == 4,
              "hit_test lands on column 2 / glyph 4");
        check(hit.source_offset == want.source_offset,
              "hit_test returns that glyph's source_offset");
        // 与源串逐字节互查：该偏移处解出来的正是「辰」（第 15 字，0 基 14）。
        check(hit.source_offset == 14 * 3, "source_offset is a byte offset (3 bytes/CJK char)");
        check(b.text[14] == U'辰', "byte offset really points at the expected codepoint");
        // 反向用例：把 x 挪到第 2 列，命中的必须是第 2 列的字，不是第 3 列
        const float mid_x2 = vertical::column_left(b.metrics, 1) + 0.5f * b.metrics.column_width();
        const vertical::Hit hit2 = vertical::hit_test(b.layout, b.metrics, mid_x2, mid_y);
        check(hit2.found && hit2.column == 1,
              "moving x one column left changes the hit column (no stale column)");
    }

    // ---- 4. 多字节混排：ASCII 与 CJK 混在一起时字节偏移不能错位 ----
    {
        Built m = build("ab中文cd", fs, lh, gap, col_h);
        check(m.text.size() == 6, "mixed string decodes to 6 codepoints");
        check(m.offsets.size() == m.text.size(), "offset table is per codepoint");
        // 期望字节偏移：a=0 b=1 中=2 文=5 c=8 d=9
        check(m.offsets[0] == 0 && m.offsets[1] == 1 && m.offsets[2] == 2 &&
              m.offsets[3] == 5 && m.offsets[4] == 8 && m.offsets[5] == 9,
              "decode_utf8_offsets tracks byte offsets across width changes");
        const vertical::Hit h = vertical::hit_test(m.layout, m.metrics,
                                                  m.metrics.origin_right - 1.0f, 0.5f);
        check(h.found && h.source_offset == m.offsets[0],
              "hit on the first glyph reports the first byte offset");
    }

    // ---- 5. 空布局：不崩、不返回伪命中 ----
    {
        reading::VerticalLayout empty;
        const vertical::Hit h = vertical::hit_test(empty, b.metrics, 10.0f, 10.0f);
        check(!h.found && h.column == -1 && h.glyph == -1,
              "empty layout yields no hit (not a fake column 0)");
        check(vertical::column_at(empty, b.metrics, 10.0f) == -1,
              "empty layout has no column index");
    }

    std::printf("vertical_mapping: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
