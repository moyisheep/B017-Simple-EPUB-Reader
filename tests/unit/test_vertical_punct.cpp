// ============================================================================
// test_vertical_punct.cpp —— F18 竖排标点专项回归（G8 悬挂 / G9 连续标点压缩 /
// G10 metrics 居中 + 小假名全量）。
//
// 覆盖：
//   G8  列首闭合标点 / 列尾开括号悬挂角色与突出偏移（hang/dy 符号与量级）。
//   G9  连续全角标点纵向步进压缩：首字满 em，后续半 em；列高不挤溢。
//   G10① IVerticalMetrics 回调居中/靠侧/步进透传；无回调时旧 0.10em 回退保留。
//   G10② 平/片假名小假名·拗音·半角小假名全量入列首禁则；全角假名不误伤。
//   离屏 Skia 渲染竖排样例 PNG（句读/引号/省略号），供肉眼核对悬挂/压缩/居中。
//
// 不创建 wxApp / 不依赖 GUI；像素通道走离屏 Skia 后端。
// ============================================================================
#include "../Render/ReadingLayout.h"
#include "../Render/RenderInterfaces.h"
#include "../Render/SdlBackend.h"
#include "../Render/SdlMetrics.h"
#include "../Platform/Platform.h"
#include "../Platform/OutputDir.h"

#include "../Render/SdlFont.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace {
int g_fail = 0;
int g_checks = 0;
void check(bool cond, const char* msg) {
    ++g_checks;
    if (!cond) { std::printf("[FAIL] %s\n", msg); ++g_fail; }
}

std::string utf8_of(uint32_t cp) {
    std::string s;
    if (cp < 0x80) s.push_back(static_cast<char>(cp));
    else if (cp < 0x800) {
        s.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        s.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        s.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        s.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        s.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        s.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
    return s;
}

int count_dark(const std::vector<uint8_t>& px, int W, int H,
               int x0, int y0, int x1, int y1) {
    int n = 0;
    x0 = std::max(0, x0); y0 = std::max(0, y0);
    x1 = std::min(W, x1); y1 = std::min(H, y1);
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) {
            const uint8_t r = px[(static_cast<size_t>(y) * W + x) * 4 + 0];
            if (r < 140) ++n;
        }
    return n;
}

// 确定性 metrics 回调：按码点返回固定度量，并记录最近一次查询口径。
struct FakeMetrics : public reading::IVerticalMetrics {
    float center_y = 0.20f;
    float side = 0.10f;
    float advance = 0.80f;
    mutable uint32_t last_cp = 0;
    mutable float last_size = 0.0f;

    reading::VerticalPunctMetrics vertical_metrics(uint32_t cp, float font_size) const override {
        last_cp = cp;
        last_size = font_size;
        reading::VerticalPunctMetrics m;
        m.center_y_em = center_y;
        m.side_em = side;
        m.advance_em = advance;
        return m;
    }
};

// 真实 FreeType bounds 度量提供者（G10①）：按字形实际 ink bounds 在 em 框内纵向居中。
struct FreeTypeBoundsMetrics : public reading::IVerticalMetrics {
    litehtml::uint_ptr hf = 0;
    explicit FreeTypeBoundsMetrics(litehtml::uint_ptr hFont) : hf(hFont) {}

    reading::VerticalFormResult vertical_glyph_form(uint32_t cp, float font_size) const override {
        (void)font_size;
        const auto rec = render::sdl_detail::lookup_font(hf);
        if (!rec || !rec->base) return reading::VerticalFormResult{};
        return render::sdl_detail::resolve_vertical_glyph_form(*rec, cp);
    }

    reading::VerticalPunctMetrics vertical_metrics(uint32_t cp, float font_size) const override {
        reading::VerticalPunctMetrics out;
        const auto rec = render::sdl_detail::lookup_font(hf);
        if (!rec || !rec->base) { out.center_y_em = 0.10f; return out; }
        FT_Face face = rec->base;
        if (FT_Get_Char_Index(face, cp) == 0) {
            for (FT_Face f : rec->css_chain) if (f && FT_Get_Char_Index(f, cp) != 0) { face = f; break; }
            if (FT_Get_Char_Index(face, cp) == 0)
                if (FT_Face fb = render::sdl_detail::fallback_face_cp(cp)) face = fb;
        }
        const float em = rec->size > 0.0f ? rec->size : font_size;
        render::sdl_detail::set_face_size(face, em);
        const float ascent = static_cast<float>(face->size->metrics.ascender) / 64.0f;
        const float descent = static_cast<float>(-face->size->metrics.descender) / 64.0f;
        FT_UInt gid = FT_Get_Char_Index(face, cp);
        if (FT_Load_Glyph(face, gid, FT_LOAD_DEFAULT) != 0) { out.center_y_em = 0.10f; return out; }
        const float inkH = static_cast<float>(face->glyph->metrics.height) / 64.0f;
        const float inkTop = -static_cast<float>(face->glyph->metrics.horiBearingY) / 64.0f;
        const float boxH = ascent + descent;
        const float centeredTop = -ascent + (boxH - inkH) * 0.5f;
        out.center_y_em = (centeredTop - inkTop) / em;
        out.advance_em = 1.0f;
        return out;
    }
};

const reading::VerticalGlyph* find_glyph(const reading::VerticalLayout& L, uint32_t cp) {
    for (const auto& col : L.columns)
        for (const auto& g : col.glyphs)
            if (g.cp == cp) return &g;
    return nullptr;
}
} // namespace

int main(int argc, char** argv) {
    namespace fs = std::filesystem;
    const fs::path out_dir =
        argc > 1 ? fs::path(argv[1])
                 : (std::getenv("SR_TEST_OUT") ? fs::path(std::getenv("SR_TEST_OUT"))
                                               : plat::output_dir("vertical-punct"));

    // ---------------- 竖排标点三回退（映射表 + 分类） ----------------
    {
        check(reading::vertical_punct_form(U'。') == 0xFE12, "punct form: 。 -> U+FE12");
        check(reading::vertical_punct_form(U'、') == 0xFE11, "punct form: 、 -> U+FE11");
        check(reading::vertical_punct_form(U'，') == 0xFE10, "punct form: ， -> U+FE10");
        check(reading::vertical_punct_form(U'：') == 0xFE13, "punct form: ： -> U+FE13");
        check(reading::vertical_punct_form(U'；') == 0xFE14, "punct form: ； -> U+FE14");
        check(reading::vertical_punct_form(U'！') == 0xFE15, "punct form: ！ -> U+FE15");
        check(reading::vertical_punct_form(U'？') == 0xFE16, "punct form: ？ -> U+FE16");
        check(reading::vertical_punct_form(U'…') == 0xFE19, "punct form: … -> U+FE19");
        check(reading::vertical_punct_form(U'—') == 0xFE31, "punct form: — -> U+FE31");
        check(reading::vertical_punct_form(U'（') == 0xFE35, "punct form: （ -> U+FE35");
        check(reading::vertical_punct_form(U'）') == 0xFE36, "punct form: ） -> U+FE36");
        check(reading::vertical_punct_form(U'【') == 0xFE3B, "punct form: 【 -> U+FE3B");
        check(reading::vertical_punct_form(U'《') == 0xFE3D, "punct form: 《 -> U+FE3D");
        check(reading::vertical_punct_form(U'「') == 0xFE41, "punct form: 「 -> U+FE41");
        check(reading::vertical_punct_form(U'」') == 0xFE42, "punct form: 」 -> U+FE42");
        check(reading::vertical_punct_form(U'甲') == 0, "punct form: non-punctuation maps to 0");
        check(reading::is_vertical_rotatable_punct(U'（'), "rotatable: （");
        check(reading::is_vertical_rotatable_punct(U'…'), "rotatable: …");
        check(!reading::is_vertical_rotatable_punct(U'。'), "non-rotatable: 。 (stays upright/dot)");
    }

    // ---------------- 竖排回退横排：含图/表/MathML 章节边界 ----------------
    {
        check(reading::html_has_vertical_unsupported("<p>x</p><img src='a.png'>"),
              "fallback: <img> triggers horizontal fallback");
        check(reading::html_has_vertical_unsupported("<TABLE><tr><td>x</td></tr></TABLE>"),
              "fallback: uppercase <TABLE> triggers fallback");
        check(reading::html_has_vertical_unsupported("<p><math><mi>x</mi></math></p>"),
              "fallback: <math> triggers fallback");
        check(reading::html_has_vertical_unsupported("<svg viewBox='0 0 1 1'></svg>"),
              "fallback: <svg> triggers fallback");
        check(!reading::html_has_vertical_unsupported("<p>甲乙丙，丁戊。</p>"),
              "fallback: plain text chapter stays vertical");
        check(!reading::html_has_vertical_unsupported("<p>the image of a math table</p>"),
              "fallback: tag names only in text do not trigger fallback");
        check(!reading::html_has_vertical_unsupported("<imgx></imgx>"),
              "fallback: unknown tag prefix does not trigger fallback");
    }

    // ---------------- G10② 小假名 / 拗音全量表覆盖 ----------------
    {
        // 平假名小假名·拗音
        const uint32_t hira[] = {
            0x3041, 0x3043, 0x3045, 0x3047, 0x3049, 0x3063,
            0x3083, 0x3085, 0x3087, 0x308E, 0x3095, 0x3096};
        // 片假名小假名·拗音（含 ヵヶ 与 ヷヸヹヺ）
        const uint32_t kata[] = {
            0x30A1, 0x30A3, 0x30A5, 0x30A7, 0x30A9, 0x30C3,
            0x30E3, 0x30E5, 0x30E7, 0x30EE, 0x30F5, 0x30F6,
            0x30F7, 0x30F8, 0x30F9, 0x30FA};
        // 半角片假名小假名
        const uint32_t half[] = {
            0xFF67, 0xFF68, 0xFF69, 0xFF6A, 0xFF6B, 0xFF6C, 0xFF6D, 0xFF6E, 0xFF6F};
        bool allSmall = true;
        for (uint32_t c : hira) if (!reading::is_kinsoku_no_start(c)) allSmall = false;
        for (uint32_t c : kata) if (!reading::is_kinsoku_no_start(c)) allSmall = false;
        for (uint32_t c : half) if (!reading::is_kinsoku_no_start(c)) allSmall = false;
        check(allSmall, "G10② all hiragana/katakana/halfwidth small kana are no-start");

        // 全角假名与普通 CJK 不得误入列首禁则。
        const uint32_t full[] = {
            0x3081, 0x3089, 0x308F, 0x3042, 0x304B, 0x30A2, 0x30AB,
            U'甲', U'乙', U'あ', U'か'};
        bool noneFull = true;
        for (uint32_t c : full) if (reading::is_kinsoku_no_start(c)) noneFull = false;
        check(noneFull, "G10② full-size kana / CJK not misclassified as no-start");
    }

    // ---------------- G9 连续标点压缩 ----------------
    {
        const float fs = 10.0f, stepY = fs * 1.0f;
        auto L = reading::layout_vertical_geometry(U"甲乙。。。", 1000.0f, fs, 1.0f, 6.0f, 300.0f);
        check(L.columns.size() == 1, "G9 repeated punctuation stays in one tall column");
        const auto& gl = L.columns[0].glyphs;
        check(gl.size() == 5, "G9 glyph count = 5");
        // 首标点满 em；后续两个标点半 em 压缩。
        check(std::abs(gl[2].advance_em - 1.0f) < 1e-4f, "G9 first punctuation full em");
        check(std::abs(gl[3].advance_em - 0.5f) < 1e-4f, "G9 2nd punctuation half em");
        check(std::abs(gl[4].advance_em - 0.5f) < 1e-4f, "G9 3rd punctuation half em");
        // 压缩后列底 < 未压缩（5 个满 em）高度。
        const float uncompressed = fs * 0.15f + 5.0f * stepY;
        check(L.height < uncompressed - stepY * 0.9f, "G9 compressed column does not overflow em box");
        // 列内 y 单调不减。
        bool topDown = true;
        for (size_t i = 1; i < gl.size(); ++i)
            if (gl[i].y < gl[i - 1].y) topDown = false;
        check(topDown, "G9 glyphs still top-to-bottom after compression");
    }

    // ---------------- G8 悬挂角色与突出偏移 ----------------
    {
        const float fs = 10.0f;
        const float hangPx = fs * 0.35f;

        // 列首闭合标点：悬挂向上（hang=1，dy<0）。
        auto head = reading::layout_vertical_geometry(U"。甲乙丙", 1000.0f, fs, 1.0f, 6.0f, 300.0f);
        check(!head.columns.empty(), "G8 head layout has column");
        const auto& f = head.columns[0].glyphs.front();
        check(f.cp == U'。', "G8 head glyph is closing period");
        check(f.hang == 1, "G8 closing at column head marked hang=1");
        check(f.dy < -hangPx * 0.5f, "G8 head closing protrudes above top edge");

        // 列尾开括号：悬挂向下（hang=2，dy>0）。
        auto tail = reading::layout_vertical_geometry(U"甲乙丙（", 1000.0f, fs, 1.0f, 6.0f, 300.0f);
        const auto& b = tail.columns[0].glyphs.back();
        check(b.cp == U'（', "G8 tail glyph is opening bracket");
        check(b.hang == 2, "G8 opening at column tail marked hang=2");
        check(b.dy > hangPx * 0.5f, "G8 tail opening protrudes below bottom edge");

        // 普通字形不带悬挂。
        auto plain = reading::layout_vertical_geometry(U"甲乙丙丁", 1000.0f, fs, 1.0f, 6.0f, 300.0f);
        bool noHang = true;
        for (const auto& col : plain.columns)
            for (const auto& g : col.glyphs)
                if (g.hang != 0) noHang = false;
        check(noHang, "G8 ordinary glyphs carry no hang flag");
    }

    // ---------------- G10① metrics 回调透传 + 回退 ----------------
    {
        const float fs = 20.0f;
        FakeMetrics fake;
        auto L = reading::layout_vertical_geometry(U"甲乙。", 1000.0f, fs, 1.0f, 6.0f, 300.0f,
                                           true, &fake);
        const reading::VerticalGlyph* p = find_glyph(L, U'。');
        check(p != nullptr, "G10① punctuation glyph located");
        if (p) {
            check(std::abs(p->dy - fs * fake.center_y) < 1e-3f,
                  "G10① center offset comes from metrics provider");
            check(std::abs(p->dx - fs * fake.side) < 1e-3f,
                  "G10① side offset comes from metrics provider");
            check(std::abs(p->advance_em - fake.advance) < 1e-4f,
                  "G10① advance comes from metrics provider");
            check(fake.last_cp == U'。' && std::abs(fake.last_size - fs) < 1e-3f,
                  "G10① provider receives cp and font_size");
        }

        // 无回调回退：标点 0.10em 居中，普通字形偏移 0。
        auto F = reading::layout_vertical_geometry(U"甲。", 1000.0f, fs, 1.0f, 6.0f, 300.0f);
        const reading::VerticalGlyph* jia = find_glyph(F, U'甲');
        const reading::VerticalGlyph* ju = find_glyph(F, U'。');
        check(jia && ju, "G10① fallback glyphs located");
        if (jia) check(std::abs(jia->dy) < 1e-3f, "G10① ordinary glyph no y offset fallback");
        if (ju) check(std::abs(ju->dy - fs * 0.10f) < 1e-3f,
                       "G10① punctuation legacy 0.10em fallback retained");
    }

    // G10① 真实 Skia bounds：按字形 ink bounds 计算居中偏移并透传到 glyph.dy。
    {
        auto sm = render::create_sdl_metrics();
        litehtml::font_description fd;
        fd.family = "Microsoft YaHei";
        fd.size = 20.0f;
        fd.weight = 400;
        litehtml::font_metrics fm{};
        litehtml::uint_ptr hf = sm ? sm->create_font(fd, &fm) : 0;
        check(hf != 0, "G10① skia font for bounds metrics created");
        if (hf != 0) {
            FreeTypeBoundsMetrics prov(hf);
            auto B = reading::layout_vertical_geometry(U"甲乙。", 1000.0f, 20.0f, 1.0f, 6.0f, 300.0f,
                                                true, &prov);
            const reading::VerticalGlyph* p = find_glyph(B, U'。');
            check(p != nullptr, "G10① bounds-metric punctuation located");
            if (p) {
                const reading::VerticalPunctMetrics pm =
                    prov.vertical_metrics(U'。', 20.0f);
                const reading::VerticalFormResult vf = prov.vertical_glyph_form(U'。', 20.0f);
                bool finite = std::isfinite(p->dy) && std::isfinite(pm.center_y_em);
                check(finite, "G10① bounds centering offset is finite");
                std::printf("[INFO] bounds center_y_em(。)=%.3f form=%u\n", pm.center_y_em,
                            static_cast<unsigned>(vf.form));
                check(std::abs(pm.center_y_em) < 0.50f,
                      "G10① bounds centering stays within em box");
                if (vf.form != 0) {
                    // 三回退命中的竖排字形自带设计位置，不再叠加句读墨迹居中位移。
                    check(std::abs(p->dy) < 1e-2f,
                          "G10① substituted vertical glyph carries no ink-centering offset");
                } else {
                    check(std::abs(p->dy - 20.0f * pm.center_y_em) < 1e-2f,
                          "G10① glyph dy matches Skia bounds centering");
                }
            }
            sm->delete_font(hf);
        }
    }

    // ---------------- 离屏 Skia 渲染：竖排样例 PNG 视觉证据 ----------------
    {
        const std::string utf8 =
            "「天地玄黄，宇宙洪荒。」日月盈昃，辰宿列张……寒来暑往，秋收冬藏。";
        std::u32string text = reading::decode_utf8(utf8);
        const float W = 420.0f, H = 620.0f, fs = 24.0f;

        auto metrics = render::create_sdl_metrics();
        auto target = render::create_sdl_target(static_cast<int>(W), static_cast<int>(H));
        check(metrics && target, "PNG sample skia metrics/target created");
        if (metrics && target) {
            litehtml::font_description fd;
            fd.family = "Microsoft YaHei";
            fd.size = fs;
            fd.weight = 400;
            litehtml::font_metrics fm{};
            litehtml::uint_ptr hf = metrics->create_font(fd, &fm);
            check(hf != 0, "PNG sample font handle created");
            FreeTypeBoundsMetrics prov(hf);
            auto layout = reading::layout_vertical_geometry(text, 300.0f, fs, 1.8f, 14.0f,
                                                            W - 10.0f, true, &prov);
            check(layout.columns.size() >= 2, "PNG sample flows into multiple columns");

            // 三回退：真实字体下句读/括号必须走非直立路径（vert 字形或 FE 表现形或旋转），
            // 且 FE 路径的 cp 必须落在 U+FE1x/U+FE3x。测试字体若三档全缺则报 FAIL 而非跳过。
            int resolved = 0, totalPunct = 0;
            int formVert = 0, formFe = 0, formRot = 0;
            bool feCpOk = true;
            for (const auto& col : layout.columns) {
                for (const auto& g : col.glyphs) {
                    if (g.form == 0) continue;
                    ++resolved;
                    if (g.form == 1) ++formVert;
                    else if (g.form == 2) ++formFe;
                    else if (g.form == 3) ++formRot;
                    if (g.form == 2 && (g.cp < 0xFE10 || g.cp > 0xFE4F)) feCpOk = false;
                }
            }
            for (char32_t c : text)
                if (reading::is_cjk_punctuation(static_cast<uint32_t>(c))) ++totalPunct;
            check(resolved > 0, "three-tier fallback resolved at least one punctuation glyph");
            check(feCpOk, "FE-path glyph cp falls in U+FE1x/U+FE3x");
            std::printf("[INFO] vertical punct resolved=%d of %d (vert=%d fe=%d rot=%d)\n",
                        resolved, totalPunct, formVert, formFe, formRot);

            target->begin(static_cast<int>(W), static_cast<int>(H));
            target->clear_background(litehtml::web_color(255, 255, 255, 255));
            const litehtml::web_color ink(0, 0, 0, 255);
            for (const auto& col : layout.columns) {
                for (const auto& g : col.glyphs) {
                    // 应用 G8/G10 记录的附加偏移（dx/dy）。
                    litehtml::position pos(g.x + g.dx, g.y + g.dy, fs, fs);
                    if (g.form != 0)
                        target->draw_text_vertical(hf, g.cp, g.gid, g.form, ink, pos);
                    else {
                        const std::string ch = utf8_of(g.cp);
                        target->draw_text(hf, ch.c_str(), ink, pos);
                    }
                }
            }
            target->end();

            const auto& px = target->rgba();
            check(px.size() == static_cast<size_t>(W) * H * 4, "PNG sample pixel buffer size");
            const int rightInk = count_dark(px, (int)W, (int)H, 360, 0, 415, 300);
            const int leftInk = count_dark(px, (int)W, (int)H, 0, 0, 70, 300);
            check(rightInk > 20, "PNG sample rightmost column rasterized ink");
            check(leftInk == 0, "PNG sample far-left empty region stays blank");

            std::error_code ec;
            fs::create_directories(out_dir, ec);
            const fs::path png = out_dir / "vertical-punct-sample.png";
            if (target->save_png(png.string())) {
                std::printf("[INFO] PNG evidence: %s\n", png.string().c_str());
            } else {
                check(false, "PNG sample save_png failed");
            }

            // 旋转兜底（form=3）：全角左括号（竖长墨迹）顺时针 90° → 墨迹包围盒应变横宽。
            target->begin(120, 120);
            target->clear_background(litehtml::web_color(255, 255, 255, 255));
            litehtml::position rpos(40.0f, 40.0f, fs, fs);
            target->draw_text_vertical(hf, 0xFF08, 0, 3, ink, rpos);
            target->end();
            {
                const auto& rpx = target->rgba();
                int bx0 = 120, by0 = 120, bx1 = -1, by1 = -1;
                for (int y = 0; y < 120; ++y)
                    for (int x = 0; x < 120; ++x)
                        if (rpx[(static_cast<size_t>(y) * 120 + x) * 4] < 140) {
                            bx0 = std::min(bx0, x); bx1 = std::max(bx1, x);
                            by0 = std::min(by0, y); by1 = std::max(by1, y);
                        }
                check(bx1 > bx0 && (bx1 - bx0) > (by1 - by0),
                      "rotate fallback: bracket ink box is wider than tall after 90° rotation");
            }
            metrics->delete_font(hf);
        }
    }

    std::printf("vertical_punct: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
