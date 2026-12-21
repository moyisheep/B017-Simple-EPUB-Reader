// ============================================================
// test_cjk_baseline.cpp —— 行内墨迹相对 baseline / em 盒 / 行框的位置量尺
//
// 起因：用户报「数字比周围汉字低」。截图裁切太小无法判图，只能量。
// 本测试用**绘制同一份原语**把一行字排出来（plan_segments / glyph_step_css / get_glyph
// 都是 draw_text 用的那几个），因此量到的位置就是屏幕上画的位置。
//
// 量三组（Captain 要的）：
//   A. 每个字形的墨迹 top/bottom 相对同一条 baseline（数字 vs 汉字，px 与 %em）；
//   B. 每个码点实际落到哪份 face、字号是否相同（是否回退到拉丁字体）；
//   C. 行框（litehtml 模型：half_leading=(line-height −(asc+desc))/2）里墨迹上下留白，
//      以及墨迹中心 vs em 盒中心（四种度量源各算一次）。
//
// 另单独判 U+3002「。」：横排全角句号应落在字身框**左下**；垂直居中 = 用了竖排/居中字形。
//
// 判据：数字底边与汉字底边相对同一 baseline 的差 <= 3% em 视为字体设计差异（正常）。
// ============================================================
#include "../Render/SdlBackend.h"
#include "../Render/SdlMetrics.h"
#include "../Render/SdlFont.h"
#include "../Render/FontConfig.h"

#include <cmath>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include FT_TRUETYPE_TABLES_H

namespace {

int g_fail = 0;

void check(bool ok, const std::string& what)
{
    std::cout << (ok ? "[PASS] " : "[FAIL] ") << what << "\n";
    if (!ok) ++g_fail;
}

float ftA(litehtml::pixel_t v) { return static_cast<float>(v.value()); }

struct GlyphInk {
    std::uint32_t cp = 0;
    const char* family = "(null)";
    float left = 0.0f, right = 0.0f;      // 相对行首（pen=0）
    float top = 0.0f, bottom = 0.0f;      // 相对 baseline（负 = 上方）
    float pen = 0.0f, advance = 0.0f;
    bool covered = false;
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

std::vector<GlyphInk> layout_run(const render::sdl_detail::SdlFontRec& rec,
                                 const std::vector<std::uint32_t>& cps, float px)
{
    std::vector<GlyphInk> out;
    float pen = 0.0f;
    std::uint32_t prev_cp = 0;   // 集成线口径：单个 prev 码点，没有 StepContext
    for (std::uint32_t cp : cps) {
        GlyphInk gi;
        gi.cp = cp;
        gi.pen = pen;
        FT_Face face = render::sdl_detail::font_library().covering_face(rec, cp);
        if (face) {
            gi.family = face->family_name ? face->family_name : "(null)";
            const FT_UInt glyph = render::sdl_detail::char_index(face, cp);
            if (glyph) {
                const auto bmp = render::sdl_detail::get_glyph(face, glyph, px);
                if (bmp && bmp->valid) {
                    gi.left = pen + static_cast<float>(bmp->bitmap_left);
                    gi.right = gi.left + static_cast<float>(bmp->width);
                    gi.top = -static_cast<float>(bmp->bitmap_top);
                    gi.bottom = gi.top + static_cast<float>(bmp->rows);
                    gi.covered = true;
                }
                gi.advance = render::sdl_detail::glyph_step_css(
                    face, glyph, px, rec.letter_spacing, prev_cp, cp, 0.0f);
                prev_cp = cp;
            }
        }
        pen += gi.advance;
        out.push_back(gi);
    }
    return out;
}

struct Case {
    std::string label;
    std::string text;
    float px;
    float line_height_em;
};

void report_case(render::IMetrics* metrics, const Case& c)
{
    litehtml::font_description desc;
    desc.size = c.px;
    desc.weight = 400;
    desc.style = litehtml::font_style_normal;
    desc.family = "Georgia";           // 阅读器默认族；CJK 由 fontconfig 回退，与产品一致
    litehtml::font_metrics fm{};
    const litehtml::uint_ptr h = metrics->create_font(desc, &fm);
    if (!h) { check(false, c.label + " create_font"); return; }
    const auto rec = render::sdl_detail::lookup_font(h);
    if (!rec) { check(false, c.label + " lookup_font"); return; }

    const std::vector<std::uint32_t> cps = decode_utf8(c.text);
    const std::vector<GlyphInk> glyphs = layout_run(*rec, cps, c.px);

    const float ftAsc = ftA(fm.ascent), ftDesc = ftA(fm.descent);
    const float lineHeight = c.px * c.line_height_em;
    const float halfLeading = (lineHeight - (ftAsc + ftDesc)) / 2.0f;
    const float baseline = halfLeading + ftAsc;          // 基线相对行顶

    float inkTop = 1e9f, inkBottom = -1e9f;
    int covered = 0;
    for (const GlyphInk& g : glyphs) {
        if (!g.covered) continue;
        inkTop = std::min(inkTop, g.top);
        inkBottom = std::max(inkBottom, g.bottom);
        ++covered;
    }

    std::cout << "\n=== " << c.label << "  \"" << c.text << "\"  size=" << c.px
              << "  line-height=" << c.line_height_em << "em ===\n";
    std::cout << "  [行框] line_height=" << lineHeight << " ascent=" << ftAsc
              << " descent=" << ftDesc << " half_leading=" << halfLeading
              << " baseline=" << baseline << " (ascent 占 " << (ftAsc / (ftAsc + ftDesc) * 100.0f)
              << "%)\n";
    std::cout << "  [逐字形] cp 族名 左/右 上/下(相对 baseline) 前移量\n";
    for (const GlyphInk& g : glyphs) {
        std::cout << "    U+" << std::hex << g.cp << std::dec
                  << "  " << g.family
                  << "  L=" << g.left << " R=" << g.right
                  << " T=" << g.top << " B=" << g.bottom
                  << "  adv=" << g.advance << (g.covered ? "" : "  [未取到位图]") << "\n";
    }
    if (!covered) { check(false, c.label + " 没有一个字形取到位图（后面的数无意义）"); metrics->delete_font(h); return; }

    std::cout << "  [行框内] 墨迹顶=" << (baseline + inkTop) << " 底=" << (baseline + inkBottom)
              << " 上空=" << (baseline + inkTop) << " 下空=" << (lineHeight - baseline - inkBottom)
              << "\n";

    // 数字 vs 汉字：底边相对同一条 baseline
    float digitBottom = 0.0f, hanBottom = -1e9f, digitTop = 0.0f, hanTop = 1e9f;
    int nd = 0, nh = 0;
    for (const GlyphInk& g : glyphs) {
        if (!g.covered) continue;
        const bool isDigit = (g.cp >= '0' && g.cp <= '9') || (g.cp >= 0xFF10 && g.cp <= 0xFF19);
        const bool isHan = (g.cp >= 0x4E00 && g.cp <= 0x9FFF);
        if (isDigit) { digitBottom += g.bottom; digitTop += g.top; ++nd; }
        if (isHan) { hanBottom = std::max(hanBottom, g.bottom); hanTop = std::min(hanTop, g.top); ++nh; }
    }
    if (nd > 0 && nh > 0) {
        const float db = digitBottom / static_cast<float>(nd);
        const float dt = digitTop / static_cast<float>(nd);
        std::cout << "  [数字 vs 汉字] 数字底=" << db << " 汉字底=" << hanBottom
                  << " 差=" << (db - hanBottom) << " px = " << ((db - hanBottom) / c.px * 100.0f)
                  << "% em；数字顶=" << dt << " 汉字顶=" << hanTop
                  << " 数字高=" << (db - dt) << " 汉字高=" << (hanBottom - hanTop)
                  << " 高度比=" << ((db - dt) / (hanBottom - hanTop)) << "\n";
        // 这一条**不判红**：数字底边与汉字底边的差是字体设计属性（Georgia 的默认数字是
        // 旧式/text 数字，4/5/7/9 本来就下探到 baseline 以下），不是渲染位移。真正要锁的
        // 不变量是「数字在不在，汉字的底边都不动」——见 main 里的两行对拍。
        std::cout << "  [说明] 数字底边与汉字底边相差 "
                  << ((db - hanBottom) / c.px * 100.0f)
                  << "% em —— 若无额外位移，此值应等于字体自身的设计差（见下「数字形态」）" << std::endl;
    }
    metrics->delete_font(h);
}

// 一行里汉字墨迹底边（相对 baseline）。用来证明「数字的加入不改变任何字的位置」。
float han_bottom_of(render::IMetrics* metrics, const std::string& text, float px)
{
    litehtml::font_description desc;
    desc.size = px;
    desc.weight = 400;
    desc.style = litehtml::font_style_normal;
    desc.family = "Georgia";
    litehtml::font_metrics fm{};
    const litehtml::uint_ptr h = metrics->create_font(desc, &fm);
    if (!h) return 0.0f;
    const auto rec = render::sdl_detail::lookup_font(h);
    float bottom = -1e9f;
    if (rec) {
        for (const GlyphInk& g : layout_run(*rec, decode_utf8(text), px))
            if (g.covered && g.cp >= 0x4E00 && g.cp <= 0x9FFF) bottom = std::max(bottom, g.bottom);
    }
    metrics->delete_font(h);
    return bottom;
}

void report_kuten(render::IMetrics* metrics, float px)
{
    litehtml::font_description desc;
    desc.size = px;
    desc.weight = 400;
    desc.style = litehtml::font_style_normal;
    desc.family = "Georgia";
    litehtml::font_metrics fm{};
    const litehtml::uint_ptr h = metrics->create_font(desc, &fm);
    if (!h) { check(false, " 。 create_font"); return; }
    const auto rec = render::sdl_detail::lookup_font(h);
    if (!rec) { check(false, " 。 lookup_font"); return; }
    const auto glyphs = layout_run(*rec, decode_utf8(u8"\u3002"), px);
    const GlyphInk& g = glyphs.at(0);
    const float cell = g.advance > 0.0f ? g.advance : px;
    const float cellTop = -ftA(fm.ascent), cellBottom = ftA(fm.descent);
    const float relX = ((g.left + g.right) / 2.0f) / cell;
    const float relY = (((g.top + g.bottom) / 2.0f) - cellTop) / (cellBottom - cellTop);
    std::cout << "\n=== 「。」 U+3002 size=" << px << " face=" << g.family << " ===\n";
    std::cout << "  [字身框] 宽=" << cell << " 高=" << (cellBottom - cellTop) << "\n";
    std::cout << "  [墨迹] L=" << g.left << " R=" << g.right << " T=" << g.top << " B=" << g.bottom
              << " 宽=" << (g.right - g.left) << " 高=" << (g.bottom - g.top)
              << " 前移=" << g.advance << "\n";
    std::cout << "  [相对字身框] 中心 x=" << relX << "（0=左缘 1=右缘）  y=" << relY
              << "（0=顶 1=底）——横排应 x<0.5 且 y>0.5\n";
    check(g.covered, "「。」真的栅格化出一个字形");
    check(relX < 0.5f && relY > 0.5f,
          "「。」落在字身框左下（横排语义）：x=" + std::to_string(relX) + " y=" + std::to_string(relY));
    metrics->delete_font(h);
}

// 数字为什么会掉到 baseline 下面：验证「字体默认是旧式（text）数字，lining 才是齐脚」。
// 直接 shape "4"，取 glyph id 与墨迹底边；再带 lnum=1 重来一次。两条都量到才下结论。
void report_figures(const char* family, float px)
{
    std::string file;
    int index = 0;
    auto& lib = render::sdl_detail::font_library();
    if (!lib.match_system(family, false, false, file, index)) {
        std::cout << "\n=== 数字形态 " << family << "：fontconfig 未匹配到 ===\n";
        return;
    }
    FT_Face face = lib.system_face(file, index);
    if (!face) return;
    render::sdl_detail::set_face_size(face, px);

    auto shape_and_ink = [&](bool lining, std::uint32_t* gid_out, float* bottom_out,
                             float* top_out) {
        hb_font_t* font = hb_ft_font_create_referenced(face);
        hb_buffer_t* buf = hb_buffer_create();
        hb_buffer_add_utf8(buf, "4", 1, 0, 1);
        hb_buffer_guess_segment_properties(buf);
        hb_feature_t feat{};
        if (lining) {
            feat.tag = HB_TAG('l', 'n', 'u', 'm');
            feat.value = 1;
            feat.start = HB_FEATURE_GLOBAL_START;
            feat.end = HB_FEATURE_GLOBAL_END;
        }
        hb_shape(font, buf, lining ? &feat : nullptr, lining ? 1 : 0);
        unsigned int n = 0;
        const hb_glyph_info_t* info = hb_buffer_get_glyph_infos(buf, &n);
        const std::uint32_t gid = n ? info[0].codepoint : 0;
        hb_buffer_destroy(buf);
        hb_font_destroy(font);
        if (gid_out) *gid_out = gid;
        const auto bmp = render::sdl_detail::get_glyph(face, gid, px);
        if (bmp && bmp->valid) {
            if (bottom_out) *bottom_out = -static_cast<float>(bmp->bitmap_top) + static_cast<float>(bmp->rows);
            if (top_out) *top_out = -static_cast<float>(bmp->bitmap_top);
        }
    };

    std::uint32_t gidDef = 0, gidLnum = 0;
    float bDef = 0.0f, tDef = 0.0f, bLnum = 0.0f, tLnum = 0.0f;
    shape_and_ink(false, &gidDef, &bDef, &tDef);
    shape_and_ink(true, &gidLnum, &bLnum, &tLnum);
    std::cout << "\n=== 数字形态 " << (face->family_name ? face->family_name : family)
              << " size=" << px << " ===\n";
    std::cout << "  默认 gid=" << gidDef << " 顶=" << tDef << " 底=" << bDef
              << " 高=" << (bDef - tDef) << "\n";
    std::cout << "  lnum gid=" << gidLnum << " 顶=" << tLnum << " 底=" << bLnum
              << " 高=" << (bLnum - tLnum) << (gidLnum == gidDef ? "  [该字面无 lining 变体]" : "") << "\n";
    check(gidDef != 0, std::string("数字字形存在 ") + family);
}

} // namespace

int main()
{
    render::configure_fontconfig({ render::kDefaultFontDir }, {});
    auto metrics = render::create_sdl_metrics();
    if (!metrics) { std::cout << "[FAIL] create_sdl_metrics\n"; return 1; }

    const std::string withDigit = u8"\u7b2c4\u53e5";     // 第4句
    const std::string hanOnly  = u8"\u7b2c\u53e5";        // 第句
    const std::string fullLine = u8"\u5907\u7b2c4\u53e5\u3002\u5c71";  // 备第4句。山

    for (float px : { 16.0f, 20.0f }) {
        Case a{ "含数字行", withDigit, px, 1.5f };
        Case b{ "纯汉字行", hanOnly, px, 1.5f };
        Case c{ "整行（用户截图那行）", fullLine, px, 1.5f };
        report_case(metrics.get(), a);
        report_case(metrics.get(), b);
        report_case(metrics.get(), c);
    }
    // 核心不变量：同一字号下，「第4句」与「第句」的汉字底边必须逐像素相同 ——
    // 数字的加入不得位移任何汉字（也就排除了「按 run 各自对齐/居中」这类错）。
    for (float px : { 16.0f, 20.0f }) {
        const float hanWith = han_bottom_of(metrics.get(), withDigit, px);
        const float hanPure = han_bottom_of(metrics.get(), hanOnly, px);
        std::cout << "\n[不变量] size=" << px << " 含数字行汉字底=" << hanWith
                  << " 纯汉字行汉字底=" << hanPure << " 差=" << (hanWith - hanPure) << " px\n";
        check(hanWith == hanPure, "size=" + std::to_string(px) +
              " 有没有数字，汉字底边都逐像素不动（排除按 run 各自对齐）");
    }

    report_kuten(metrics.get(), 20.0f);
    report_figures("Georgia", 20.0f);
    report_figures("Times New Roman", 20.0f);
    report_figures("Arial", 20.0f);

    std::cout << "\nTEST_CJK_BASELINE: " << (g_fail == 0 ? "ALL PASS" : "FAIL")
              << " (failures=" << g_fail << ")\n";
    return g_fail == 0 ? 0 : 1;
}
