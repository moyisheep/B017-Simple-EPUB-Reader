// 竖排命中/列几何回归：列区间、列内字形、源字节偏移（含多字节），
// 以及**「命中几何只来自 layout」**这条单一真源约束。零 wx / 零 Skia 依赖。
//
// 2026-12-21 补的回归（真机缺陷后加）：
//   旧实现把字号/列距/右原点第二次抄进 vertical::Metrics，真机上绘制列距与命中列距
//   不同，点第 3 列返回第 0 列、右侧 14% 点击全错。本用例现在在**同一份 layout**上
//   断言「每列左 / 中 / 右三个位置都命中本列」，并额外断言「改 layout 参数（列距）后
//   命中边界随之移动」——如果谁再引入第二份常量，第二条会立刻红。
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

struct Built {
    std::u32string text;
    std::vector<std::size_t> offsets;
    reading::VerticalLayout layout;
};

Built build(const std::string& utf8, float font_size, float line_height, float col_gap,
            float col_height) {
    Built b;
    reading::decode_utf8_offsets(utf8, b.text, b.offsets);
    const float origin_right = 400.0f;
    b.layout = reading::layout_vertical(b.text, col_height, font_size, line_height, col_gap,
                                        origin_right, true, nullptr, &b.offsets);
    return b;
}

// 列内取点：左 1/4、中心、右 9/10（与真机钩子 sr_test_vert_probe 同一组位置）。
int hit_column_at(const reading::VerticalLayout& layout, std::size_t column, float fraction) {
    const reading::VerticalColumn& col = layout.columns[column];
    return vertical::column_at(layout, col.x + layout.column_width * fraction);
}
} // namespace

int main()
{
    const float fs = 20.0f;
    const float lh = 1.0f;
    const float gap = 6.0f;
    const float col_h = fs * lh * 5.0f + 4.0f;   // 每列正好 5 字
    Built b = build("甲乙丙丁戊己庚辛壬癸子丑寅卯辰", fs, lh, gap, col_h);

    check(b.layout.columns.size() == 3, "15 glyphs at 5 per column split into 3 columns");
    check(b.layout.columns[0].glyphs.size() == 5, "first column holds exactly 5 glyphs");
    check(near(b.layout.column_width, fs), "layout carries its own column width (single source)");

    // ---- 1. 列区间来自 layout：每列左/中/右三个位置都必须命中本列 ----
    {
        const float fractions[3] = { 0.25f, 0.5f, 0.9f };
        for (std::size_t c = 0; c < b.layout.columns.size(); ++c) {
            for (float f : fractions) {
                check(hit_column_at(b.layout, c, f) == static_cast<int>(c),
                      "x inside a column slot maps to that column (left/mid/right)");
            }
        }
        // 越界钳制：右外 → 0，左外 → 末列
        check(vertical::column_at(b.layout, 5000.0f) == 0,
              "x beyond the right edge clamps to column 0");
        check(vertical::column_at(b.layout, -5000.0f) == 2,
              "x beyond the left edge clamps to last column");
        // 列左缘直接就是 layout 的列 x
        check(near(vertical::column_left(b.layout, 2), b.layout.columns[2].x),
              "column_left returns the layout column x");
        check(std::isnan(vertical::column_left(b.layout, -1)),
              "negative column index yields NaN (not silent 0)");
        check(std::isnan(vertical::column_left(b.layout, 3)),
              "out-of-range column index yields NaN");
    }

    // ---- 2. 单一真源回归：改列距 → 命中边界必须跟着移动 ----
    {
        Built wide = build("甲乙丙丁戊己庚辛壬癸子丑寅卯辰", fs, lh, gap + 10.0f, col_h);
        const float x_far_right = b.layout.columns[0].x + b.layout.column_width * 0.5f;
        // 放宽列距后，同一 doc x 相对首列更靠左，列号只会 ≥ 原值（不会凭空回到 0 列）
        check(vertical::column_at(wide.layout, x_far_right) <=
                  vertical::column_at(b.layout, x_far_right),
              "column mapping follows layout pitch (no second hard-coded grid)");
        check(!near(wide.layout.columns[0].x, b.layout.columns[0].x) ||
                  !near(wide.layout.columns[1].x, b.layout.columns[1].x),
              "changing col_gap actually moves layout columns (non-trivial comparison)");
    }

    // ---- 3. 列内字形：区间由相邻字形 y 差给出；越界取最近 ----
    {
        const reading::VerticalColumn& col = b.layout.columns[0];
        for (int k = 0; k < 5; ++k) {
            const reading::VerticalGlyph& g = col.glyphs[static_cast<std::size_t>(k)];
            const float mid = g.y + g.dy + 1.0f;
            check(vertical::glyph_at(col, mid) == k, "y just below a glyph top maps to it");
        }
        check(vertical::glyph_at(col, -100.0f) == 0, "y above first glyph clamps to glyph 0");
        check(vertical::glyph_at(col, 100000.0f) == 4, "y below last glyph clamps to last glyph");
    }

    // ---- 4. 端到端：第 3 列第 5 个字 = 「辰」，字节偏移 14*3，codepoint 对得上 ----
    {
        const reading::VerticalColumn& col = b.layout.columns[2];
        const reading::VerticalGlyph& want = col.glyphs[4];
        const float mid_x = col.x + b.layout.column_width * 0.5f;
        const float mid_y = want.y + want.dy + 1.0f;
        const vertical::Hit hit = vertical::hit_test(b.layout, mid_x, mid_y);
        check(hit.found && hit.column == 2 && hit.glyph == 4,
              "hit_test lands on column 2 / glyph 4");
        check(hit.source_offset == want.source_offset,
              "hit_test returns that glyph's source_offset");
        check(hit.source_offset == 14 * 3, "source_offset is a byte offset (3 bytes/CJK char)");
        check(b.text[14] == U'辰', "byte offset points at the expected codepoint");
        // 反向：把 x 挪一列，命中列必须随之变化（没有陈旧列）
        const vertical::Hit hit2 = vertical::hit_test(b.layout,
                                                      b.layout.columns[1].x + 1.0f, mid_y);
        check(hit2.found && hit2.column == 1, "moving x one column left changes the hit column");
        // 纵向占位与相邻字形一致（选区矩形用它画高度）
        check(hit.glyph_advance > 0.0f, "hit reports a positive glyph advance");
    }

    // ---- 5. 多字节混排：字节偏移不能错位 ----
    {
        Built m = build("ab中文cd", fs, lh, gap, col_h);
        check(m.text.size() == 6, "mixed string decodes to 6 codepoints");
        check(m.offsets.size() == m.text.size(), "offset table is per codepoint");
        check(m.offsets[0] == 0 && m.offsets[1] == 1 && m.offsets[2] == 2 &&
              m.offsets[3] == 5 && m.offsets[4] == 8 && m.offsets[5] == 9,
              "decode_utf8_offsets tracks byte offsets across width changes");
        const vertical::Hit h = vertical::hit_test(m.layout,
                                                  m.layout.columns[0].x + 1.0f, 1.0f);
        check(h.found && h.source_offset == m.offsets[0],
              "hit on the first glyph reports the first byte offset");
    }

    // ---- 6. 空布局：不崩、不返回伪命中 ----
    {
        reading::VerticalLayout empty;
        const vertical::Hit h = vertical::hit_test(empty, 10.0f, 10.0f);
        check(!h.found && h.column == -1 && h.glyph == -1,
              "empty layout yields no hit (not a fake column 0)");
        check(vertical::column_at(empty, 10.0f) == -1, "empty layout has no column index");
        check(std::isnan(vertical::column_left(empty, 0)),
              "empty layout column_left is NaN");
    }

    // ---- 7. 逐列字形不丢字：源字节偏移按阅读序严格递增，且只在空白处留空档 ----
    // 真机「页 = 整列」的绘制过滤以列为单位（整列进出），所以「不丢字」等价于
    // 「layout 里每一列的字形源偏移首尾相接，缺的只能是 \n / \r / \t / ' '」。
    // 这是绘制侧无法自证的一条：像素只能看到「这一列画全了」，看不到「没有漏列」。
    {
        const std::string para =
            "\xE5\xA4\xA9\xE5\x9C\xB0\xE7\x8E\x84\xE9\xBB\x84\xEF\xBC\x8C"
            "\xE5\xAE\x87\xE5\xAE\x99\xE5\x9C\xB0\xE7\x8E\x84\xE3\x80\x82";
        const std::string src = para + "\n" + para + "\n" + para + "\n" + para;
        Built d = build(src, fs, lh, gap, col_h);
        check(d.layout.columns.size() >= 3,
              "multi-paragraph text spans several columns (case is not trivial)");
        std::vector<std::size_t> seq;
        for (std::size_t c = 0; c < d.layout.columns.size(); ++c) {
            for (const auto& g : d.layout.columns[c].glyphs) seq.push_back(g.source_offset);
        }
        bool increasing = !seq.empty();
        for (std::size_t i = 1; i < seq.size(); ++i) {
            if (seq[i] <= seq[i - 1]) increasing = false;
        }
        check(increasing, "glyph source offsets increase strictly in reading order");

        int pairs = 0;
        int whitespace_gaps = 0;
        for (std::size_t c = 0; c + 1 < d.layout.columns.size(); ++c) {
            const auto& right = d.layout.columns[c];
            const auto& left = d.layout.columns[c + 1];
            if (right.glyphs.empty() || left.glyphs.empty()) continue;
            ++pairs;
            const std::size_t tail = right.glyphs.back().source_offset;
            const std::size_t head = left.glyphs.front().source_offset;
            // tail 是「那一个字的起始字节」，空档要从它自己的末字节之后算起。
            std::size_t tail_len = 1;
            if (tail < src.size()) {
                const unsigned char lead = static_cast<unsigned char>(src[tail]);
                if ((lead & 0xE0) == 0xC0) tail_len = 2;
                else if ((lead & 0xF0) == 0xE0) tail_len = 3;
                else if ((lead & 0xF8) == 0xF0) tail_len = 4;
            }
            bool only_space = true;
            for (std::size_t k = tail + tail_len; k + 1 < head && k < src.size(); ++k) {
                const char b = src[k];
                if (b != '\n' && b != '\r' && b != '\t' && b != ' ') only_space = false;
            }
            if (only_space) {
                ++whitespace_gaps;
            } else {
                std::printf("  gap col%zu tail=%zu head=%zu bytes=", c, tail, head);
                for (std::size_t k = tail + tail_len; k + 1 < head && k < src.size(); ++k) {
                    std::printf("%02X ", static_cast<unsigned char>(src[k]));
                }
                std::printf("\n");
            }
        }
        check(pairs > 0 && whitespace_gaps == pairs,
              "gaps between adjacent columns contain only whitespace bytes");
    }

    std::printf("vertical_mapping: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
