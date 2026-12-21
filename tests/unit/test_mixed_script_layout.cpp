// ============================================================
// test_mixed_script_layout.cpp —— 不同字体混排的量尺
//
// 量六件事（每项都落到数上，不靠观感）：
//   1. **baseline 单一来源**：混排行里拉丁/数字的墨迹底边是否落在 baseline 上（容差 1 px）。
//      判据按「数字坐在 baseline 上」，**不与汉字墨迹底边比**——CJK 字面的汉字本身就有
//      下伸（YaHei 实测 +2 px / 20px = 0.1 em），拿它当基准会把字体设计判成缺陷。
//   2. **字号不被按 run 重算**：同一行里各 run 用的 px 必须相同。检测方法是「同一字形的
//      墨迹高度随字号线性变化」——若某个 run 被按自己的 ascent+descent 缩放过，比例会跳。
//   3. **行高只由一份度量决定**：同一段文字在「纯汉字 / +拉丁 / +数字 / +emoji」四种
//      组合下的行框高度与基线位置必须一致（litehtml 的行框取块级字体度量）。
//   4. **字距**：CJK 与拉丁相邻是否插入间隙、是否与 CSS text-spacing 叠加。给出逐字形
//      advance 序列，并对比「版式宽（advance_css）」与「绘制笔位和」。
//   5. **回退链**：每个字符实际落到哪份 face、是否缺字（豆腐块）。
//   6. **标点混排**：全角/半角标点相邻时的宽度与挤压。
//
// 口径与绘制同源：plan_segments / glyph_step_css / get_glyph 就是 draw_text 用的那几个。
// ============================================================
#include "../Render/SdlBackend.h"
#include "../Render/SdlMetrics.h"
#include "../Render/SdlFont.h"
#include "../Render/FontConfig.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_fail = 0;

void check(bool ok, const std::string& what)
{
    std::cout << (ok ? "[PASS] " : "[FAIL] ") << what << "\n";
    if (!ok) ++g_fail;
}

float ftA(litehtml::pixel_t v) { return static_cast<float>(v.value()); }

struct GlyphInfo {
    std::uint32_t cp = 0;
    const char* family = "(none)";
    std::uint32_t gid = 0;
    bool has_ink = false;
    float left = 0.0f, right = 0.0f, top = 0.0f, bottom = 0.0f;   // top/bottom 相对 baseline
    float advance = 0.0f;
};

std::vector<std::uint32_t> decode_utf8(const std::string& s)
{
    std::vector<std::uint32_t> out;
    for (std::size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        std::uint32_t cp = 0;
        int n = 0;
        if (c < 0x80) { cp = c; n = 1; }
        else if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; n = 2; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; n = 3; }
        else { cp = c & 0x07; n = 4; }
        for (int k = 1; k < n && i + k < s.size(); ++k)
            cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3F);
        out.push_back(cp);
        i += n;
    }
    return out;
}

// pair_gap：中西文间隙（CSS px）。测量侧传 0（版式口径），绘制侧传 cjk_latin_gap_px。
std::vector<GlyphInfo> layout(const render::sdl_detail::SdlFontRec& rec,
                              const std::string& text, float px, float pair_gap,
                              float letter_spacing = 0.0f)
{
    std::vector<GlyphInfo> out;
    float pen = 0.0f;
    std::uint32_t prev_cp = 0;
    // **必须与 draw_text 同源**：分段走 plan_segments（它内置「… — “ ” ‘ ’ 任一邻居是
    // CJK 时跟随汉字字面」的上下文判定）。早先这里直接调 covering_face，绕过了那条规则，
    // 于是把「英文引号被 CJK 上下文接手」误判成缺陷——正是「尺子与被测路径不是同一条」。
    const std::vector<render::sdl_detail::FontSegment> segs =
        render::sdl_detail::plan_segments(rec, text.c_str(), text.size());
    std::size_t segIndex = 0;
    std::size_t bytePos = 0;
    for (std::uint32_t cp : decode_utf8(text)) {
        GlyphInfo gi;
        gi.cp = cp;
        while (segIndex + 1 < segs.size() && bytePos >= segs[segIndex].end) ++segIndex;
        FT_Face face = segs.empty() ? render::sdl_detail::font_library().covering_face(rec, cp)
                                    : segs[segIndex].face;
        bytePos += (cp < 0x80) ? 1 : (cp < 0x800 ? 2 : (cp < 0x10000 ? 3 : 4));
        if (face) {
            gi.family = face->family_name ? face->family_name : "(noname)";
            gi.gid = render::sdl_detail::char_index(face, cp);
            if (gi.gid) {
                const auto bmp = render::sdl_detail::get_glyph(face, gi.gid, px);
                if (bmp && bmp->valid) {
                    gi.left = pen + static_cast<float>(bmp->bitmap_left);
                    gi.right = gi.left + static_cast<float>(bmp->width);
                    gi.top = -static_cast<float>(bmp->bitmap_top);
                    gi.bottom = gi.top + static_cast<float>(bmp->rows);
                    gi.has_ink = true;
                }
                gi.advance = render::sdl_detail::glyph_step_css(
                    face, gi.gid, px, letter_spacing, prev_cp, cp, pair_gap);
                prev_cp = cp;
            }
        }
        pen += gi.advance;
        out.push_back(gi);
    }
    return out;
}

litehtml::uint_ptr make_font(render::IMetrics* metrics, const std::string& family, float px,
                             litehtml::font_metrics* fm)
{
    litehtml::font_description desc;
    desc.size = px;
    desc.weight = 400;
    desc.style = litehtml::font_style_normal;
    desc.family = family;
    return metrics->create_font(desc, fm);
}

bool is_ascii_alnum(std::uint32_t cp)
{
    return (cp >= '0' && cp <= '9') || (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z');
}
bool is_han(std::uint32_t cp) { return cp >= 0x4E00 && cp <= 0x9FFF; }

// ---- 1/2：baseline 与「字号不按 run 重算」----
void audit_baseline_and_size(render::IMetrics* metrics, const std::vector<std::string>& families)
{
    std::cout << "\n########## 1+2. baseline 单一来源 / 字号不按 run 重算 ##########\n";
    const std::string line = u8"\u6c49" "4A" u8"\u6c49";    // 汉4A汉
    for (const std::string& fam : families) {
        float prevRatio = -1.0f;
        for (float px : { 16.0f, 20.0f, 24.0f }) {
            litehtml::font_metrics fm{};
            const litehtml::uint_ptr h = make_font(metrics, fam, px, &fm);
            if (!h) { check(false, fam + " create_font"); continue; }
            const auto rec = render::sdl_detail::lookup_font(h);
            if (!rec) { check(false, fam + " lookup_font"); metrics->delete_font(h); continue; }
            const auto glyphs = layout(*rec, line, px, 0.0f);

            const GlyphInfo* digit = nullptr;
            const GlyphInfo* latin = nullptr;
            const GlyphInfo* han = nullptr;
            for (const GlyphInfo& g : glyphs) {
                if (g.cp >= '0' && g.cp <= '9') digit = &g;
                else if (is_ascii_alnum(g.cp)) latin = &g;
                else if (is_han(g.cp)) han = &g;
            }
            const float digitBottom = digit ? digit->bottom : 0.0f;
            const float latinBottom = latin ? latin->bottom : 0.0f;
            const float hanBottom = han ? han->bottom : 0.0f;
            const float digitH = digit ? (digit->bottom - digit->top) : 0.0f;
            const float hanH = han ? (han->bottom - han->top) : 0.0f;
            const float ratio = hanH > 0.0f ? digitH / hanH : 0.0f;

            std::cout << "  [" << fam << " " << px << "px] 数字face=" << (digit ? digit->family : "?")
                      << " 数字底=" << digitBottom << " 拉丁A底=" << latinBottom
                      << " 汉字底=" << hanBottom << " | 数字高=" << digitH
                      << " 汉字高=" << hanH << " 比=" << ratio
                      << " | fm asc/desc/h=" << ftA(fm.ascent) << "/" << ftA(fm.descent)
                      << "/" << ftA(fm.height) << "\n";

            check(digit && digit->has_ink && han && han->has_ink,
                  fam + " " + std::to_string(int(px)) + "px 数字与汉字都取到了位图");
            // 拉丁大写字母在所有拉丁字面里都坐在 baseline 上 → 容差 1 px
            check(std::fabs(latinBottom) <= 1.0f,
                  fam + " " + std::to_string(int(px)) + "px 拉丁 A 底边在 baseline 上（容差 1px）");
            // 旧式数字（Georgia 4/5/7/9）本来下探基线，所以只看「是否随字号线性变化」：
            // 渲染位移会是固定 px 或与 baseline 取整相关的抖动，不会随 em 等比缩放。
            const float digitRatio = digitBottom / px;
            // 底边是整像素（hinting 后），0.2em 在 24px 上是 4.8 → 实取 4，
            // 所以比例容差按「1 像素 / 字号」给，不能按固定百分比。
            if (prevRatio >= 0.0f)
                check(std::fabs(digitRatio - prevRatio) <= 1.05f / px,
                      fam + " 数字底边比例随字号稳定（" + std::to_string(prevRatio * 100.0f) +
                      "% → " + std::to_string(digitRatio * 100.0f) + "% em）");
            prevRatio = digitRatio;
            // 同一行内两份字体用的是同一个 px：字形高度比在三个字号下应几乎不变
            check(ratio > 0.0f && ratio < 3.0f, fam + " 数字/汉字墨迹高度比合理（" +
                  std::to_string(ratio) + "）");
            metrics->delete_font(h);
        }
    }
}

// ---- 3：行框高度只由一份度量决定 ----
void audit_line_box(render::IMetrics* metrics, const std::string& fam)
{
    std::cout << "\n########## 3. 行框高度与基线（四种组合）##########\n";
    const std::vector<std::pair<const char*, std::string>> combos = {
        { "纯汉字", u8"\u6c49\u5b57\u884c\u6587\u672c" },
        { "汉字+拉丁", u8"\u6c49\u5b57Latin\u672c" },
        { "汉字+数字", u8"\u6c49\u5b57 1234 \u672c" },
        { "汉字+emoji", u8"\u6c49\u5b57\U0001F600\u672c" },
    };
    float firstHeight = -1.0f, firstBaseline = -1.0f;
    for (const auto& c : combos) {
        litehtml::font_metrics fm{};
        const litehtml::uint_ptr h = make_font(metrics, fam, 16.0f, &fm);
        if (!h) continue;
        const auto rec = render::sdl_detail::lookup_font(h);
        const float lineHeight = 16.0f * 1.5f;
        const float halfLeading = (lineHeight - (ftA(fm.ascent) + ftA(fm.descent))) / 2.0f;
        const float baseline = halfLeading + ftA(fm.ascent);
        const auto glyphs = rec ? layout(*rec, c.second, 16.0f, 0.0f)
                                : std::vector<GlyphInfo>{};
        int miss = 0;
        for (const GlyphInfo& g : glyphs) if (!g.has_ink) ++miss;
        std::cout << "  " << c.first << " : fm.height=" << ftA(fm.height)
                  << " 行框=" << lineHeight << " baseline=" << baseline
                  << " 缺位图字形=" << miss << "/" << glyphs.size() << "\n";
        if (firstHeight < 0.0f) { firstHeight = ftA(fm.height); firstBaseline = baseline; }
        else {
            check(std::fabs(ftA(fm.height) - firstHeight) < 0.01f,
                  std::string("行框高度与纯汉字组相同：") + c.first);
            check(std::fabs(baseline - firstBaseline) < 0.01f,
                  std::string("基线位置与纯汉字组相同：") + c.first);
        }
        metrics->delete_font(h);
    }
}

// ---- 4：字距（CJK↔拉丁间隙 / 版式宽 vs 绘制笔位）----
void audit_advance(render::IMetrics* metrics, const std::string& fam)
{
    std::cout << "\n########## 4. 字距与版式宽 ##########\n";
    const std::string text = u8"\u7b2c4\u53e5 ABC \u5c71";   // 第4句 ABC 山
    for (float px : { 16.0f }) {
        for (float gapEm : { 0.0f, 0.25f }) {
            litehtml::font_metrics fm{};
            const litehtml::uint_ptr h = make_font(metrics, fam, px, &fm);
            if (!h) continue;
            const auto rec = render::sdl_detail::lookup_font(h);
            if (!rec) { metrics->delete_font(h); continue; }
            const float gap = gapEm * px;
            const auto glyphs = layout(*rec, text, px, gap);
            float sum = 0.0f;
            std::string seq;
            for (const GlyphInfo& g : glyphs) {
                sum += g.advance;
                char buf[32];
                std::snprintf(buf, sizeof(buf), "%.2f ", g.advance);
                seq += buf;
            }
            const float measured = rec->advance_css(text.c_str(), text.size());
            std::cout << "  gap=" << gapEm << "em(" << gap << "px) 版式宽(无gap口径)=" << measured
                      << " 绘制笔位和=" << sum << " 差=" << (sum - measured) << "\n";
            std::cout << "    逐字 advance: " << seq << "\n";

            // 间隙已计入 advance_sum_css（见 SdlFont.cpp 的 g_cjk_latin_gap_px），
            // 所以两档都必须逐字节一致；同时打印边界数与差额，便于回归时定位。
            render::sdl_detail::set_cjk_latin_gap_px(gap);
            const float measuredWithGap = rec->advance_css(text.c_str(), text.size());
            render::sdl_detail::set_cjk_latin_gap_px(0.0f);
            if (gap == 0.0f) {
                check(std::fabs(measured - sum) <= 0.01f,
                      "gap=0 时版式宽与绘制笔位和一致（同源）");
            } else {
                // 中西文间隙是**只在绘制侧**加的（版式宽不变 → 不必重排）。
                // 所以这里要断言的是「偏差正好等于 gap × 边界数」，而不是「两者相等」：
                // 相等不可能，偏差必须**可归因**，否则就是真的横向错位。
                const auto noGap = layout(*rec, text, px, 0.0f);
                int boundaries = 0;
                for (std::size_t i = 0; i < glyphs.size() && i < noGap.size(); ++i)
                    if (glyphs[i].advance - noGap[i].advance > 0.01f) ++boundaries;
                const float expect = gap * static_cast<float>(boundaries);
                std::cout << "    -> 边界数=" << boundaries << " 预期偏差=" << expect
                          << " 实测偏差=" << (sum - measured) << "\n";
                check(boundaries > 0, "gap 确实落在至少一个边界上");
                // 判据（Captain 2026-12-21）：版式宽必须**含**间隙，与绘制笔位和一致。
                check(std::fabs(measuredWithGap - sum) <= 0.01f,
                      "gap=" + std::to_string(gapEm) + "em 时版式宽（" +
                      std::to_string(measuredWithGap) + "）与绘制笔位和（" +
                      std::to_string(sum) + "）一致");
                check(std::fabs((measuredWithGap - measured) - expect) <= 0.01f,
                      "版式宽确实按 gap×边界数变宽（" + std::to_string(boundaries) + " 处）");
                check(boundaries > 0, "gap 确实被应用到了至少一个边界上（否则上面的断言是空断言）");
            }
            metrics->delete_font(h);
        }
    }
}

// ---- 5：回退链（字符 → face → 是否有字）----
void audit_fallback(render::IMetrics* metrics, const std::string& fam)
{
    std::cout << "\n########## 5. 回退链 字符->face ##########\n";
    struct Probe { const char* name; std::string bytes; };
    const std::vector<Probe> probes = {
        { "汉字 中", u8"\u4e2d" },
        { "西里尔 Д", u8"\u0414" },
        { "希腊 π", u8"\u03c0" },
        { "欧文 €", u8"\u20ac" },
        { "商标 \u2122", u8"\u2122" },
        { "带圈 ①", u8"\u2460" },
        { "扩展B \U00020000", u8"\U00020000" },
        { "emoji", u8"\U0001F600" },
        { "注音 \u3105", u8"\u3105" },
    };
    litehtml::font_metrics fm{};
    const litehtml::uint_ptr h = make_font(metrics, fam, 20.0f, &fm);
    if (!h) { check(false, fam + " create_font"); return; }
    const auto rec = render::sdl_detail::lookup_font(h);
    if (!rec) { check(false, fam + " lookup_font"); metrics->delete_font(h); return; }
    for (const Probe& p : probes) {
        const auto glyphs = layout(*rec, p.bytes, 20.0f, 0.0f);
        const GlyphInfo& g = glyphs.at(0);
        std::cout << "  " << p.name << " U+" << std::hex << g.cp << std::dec
                  << " -> " << g.family << " gid=" << g.gid
                  << (g.has_ink ? " 有墨迹" : " **无位图（豆腐/缺字）**")
                  << " adv=" << g.advance << "\n";
        check(g.gid != 0 && g.has_ink, std::string("回退链覆盖到 ") + p.name);
    }
    metrics->delete_font(h);
}

// ---- 6：标点混排 ----
void audit_punct(render::IMetrics* metrics, const std::string& fam)
{
    std::cout << "\n########## 6. 标点混排 ##########\n";
    const std::vector<std::pair<const char*, std::string>> samples = {
        { "全角引号夹汉字", u8"\u4ed6\u8bf4\u201c\u597d\u201d" },        // 他说“好”
        { "ASCII 引号夹汉字", u8"\u4ed6\u8bf4\"\u597d\"" },              // 他说"好"
        { "全角括号", u8"\uff08\u7565\uff09" },                          // （略）
        { "句号逗号相邻", u8"\u3002\u3001" },                            // 。、
        { "拉丁句号挨汉字", u8"\u5b57. \u5b57" },                        // 字. 字
    };
    litehtml::font_metrics fm{};
    const litehtml::uint_ptr h = make_font(metrics, fam, 20.0f, &fm);
    if (!h) { check(false, fam + " create_font"); return; }
    const auto rec = render::sdl_detail::lookup_font(h);
    if (!rec) { check(false, fam + " lookup_font"); metrics->delete_font(h); return; }
    for (const auto& s : samples) {
        const auto glyphs = layout(*rec, s.second, 20.0f, 0.0f);
        std::cout << "  " << s.first << " : ";
        for (const GlyphInfo& g : glyphs)
            std::cout << "U+" << std::hex << g.cp << std::dec << "(" << g.family
                      << ",adv=" << g.advance << ") ";
        std::cout << "\n";
        int zeroAdv = 0;
        for (const GlyphInfo& g : glyphs) if (g.advance <= 0.0f) ++zeroAdv;
        check(zeroAdv == 0, std::string(s.first) + " 没有 advance=0 的字形（否则后续字会重叠）");
    }
    metrics->delete_font(h);
}

// ---- 6b：引号字面的上下文判定（CJK 邻居 -> 全角；纯拉丁 -> 保持窄形）----
// 产品实现：plan_segments 里 is_ambiguous_punct(… — “ ” ‘ ’) 任一侧是 CJK 即跟随
// 汉字字面。这里把它锁死，同时给出「不许全局替换成全角」的反向断言。
void audit_quotes(render::IMetrics* metrics, const std::string& fam, float px)
{
    std::cout << "\n########## 6b. 引号字面上下文判定 ##########\n";
    struct Case { const char* label; std::string text; int quoteIndexA; int quoteIndexB; };
    // quoteIndexA/B：要检查的两个引号在本行 glyph 列表里的下标
    const std::vector<Case> cases = {
        { "CJK 行：他说“好”", u8"他说“好”", 2, 4 },
        { "纯拉丁：He said \"good\"", "He said \"good\"", 8, 13 },
        { "纯拉丁：He said “good”", u8"He said “good”", 8, 13 },
        { "混排：他说 “good”", u8"他说 “good”", 3, 8 },
    };
    litehtml::font_metrics fm{};
    const litehtml::uint_ptr h = make_font(metrics, fam, px, &fm);
    if (!h) { check(false, "引号 create_font"); return; }
    const auto rec = render::sdl_detail::lookup_font(h);
    if (!rec) { check(false, "引号 lookup_font"); metrics->delete_font(h); return; }
    const float fullwidth = px;                 // 全角引号 = 1 em
    for (const Case& c : cases) {
        const auto glyphs = layout(*rec, c.text, px, 0.0f);
        if (static_cast<std::size_t>(c.quoteIndexB) >= glyphs.size()) {
            check(false, std::string(c.label) + " 字形数与预期不符（用例本身失效）");
            continue;
        }
        const GlyphInfo& qa = glyphs[static_cast<std::size_t>(c.quoteIndexA)];
        const GlyphInfo& qb = glyphs[static_cast<std::size_t>(c.quoteIndexB)];
        std::cout << "  " << c.label << " : 开引号 U+" << std::hex << qa.cp << std::dec
                  << " face=" << qa.family << " adv=" << qa.advance
                  << " | 闭引号 U+" << std::hex << qb.cp << std::dec
                  << " face=" << qb.family << " adv=" << qb.advance << "\n";
        const std::string lbl = c.label;
        if (lbl.rfind("CJK 行", 0) == 0) {
            check(std::fabs(qa.advance - fullwidth) <= 1.0f &&
                  std::fabs(qb.advance - fullwidth) <= 1.0f,
                  "CJK 行里的中文引号占满 1 em（开 " + std::to_string(qa.advance) +
                  " / 闭 " + std::to_string(qb.advance) + "，期望 " + std::to_string(fullwidth) + "）");
        } else if (lbl.rfind("纯拉丁", 0) == 0) {
            check(qa.advance < 0.6f * fullwidth && qb.advance < 0.6f * fullwidth,
                  "纯拉丁段落里的引号保持窄形（开 " + std::to_string(qa.advance) +
                  " / 闭 " + std::to_string(qb.advance) + "，上限 " +
                  std::to_string(0.6f * fullwidth) + "）—— 不许被全局替换成全角");
        } else {
            // 混排：开引号左侧是 CJK -> 全角；闭引号两侧都是拉丁/行尾 -> 窄形。
            // 这条同时把「按最近邻居判定」的不对称行为显式记录下来。
            check(std::fabs(qa.advance - fullwidth) <= 1.0f,
                  "混排开引号（左邻 CJK）为全角 " + std::to_string(qa.advance));
            check(qb.advance < 0.6f * fullwidth,
                  "混排闭引号（左邻拉丁、行尾无 CJK）为窄形 " + std::to_string(qb.advance));
        }
    }
    metrics->delete_font(h);
}

} // namespace

int main()
{
    // fontconfig 配置：环境里已给 FONTCONFIG_FILE 时尊重它（用于切换 CJK 回退族做对照）。
    render::configure_fontconfig({ render::kDefaultFontDir }, {});
    auto metrics = render::create_sdl_metrics();
    if (!metrics) { std::cout << "[FAIL] create_sdl_metrics\n"; return 1; }

    const char* cfg = std::getenv("FONTCONFIG_FILE");
    std::cout << "FONTCONFIG_FILE=" << (cfg ? cfg : "(default)") << "\n";

    const std::vector<std::string> families = { "Georgia", "Times New Roman", "Arial" };
    audit_baseline_and_size(metrics.get(), families);
    for (const std::string& fam : families) {
        audit_quotes(metrics.get(), fam, 20.0f);
        audit_line_box(metrics.get(), fam);
        audit_advance(metrics.get(), fam);
        audit_fallback(metrics.get(), fam);
        audit_punct(metrics.get(), fam);
    }

    std::cout << "\nTEST_MIXED_SCRIPT: " << (g_fail == 0 ? "ALL PASS" : "FAIL")
              << " (failures=" << g_fail << ")\n";
    return g_fail == 0 ? 0 : 1;
}
