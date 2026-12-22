// test_font_fallback.cpp —— 中文回退链逐字符审计（只读探针）。
//
// 目的：包内没有任何字体的中文书（语料中 19 本 / 5.2%）完全押在回退链上，
// 而 fontconfig 对「不存在/未指定族名」永不报错，只会安静地给一个最佳猜测。
// 本用例把每个字符**实际命中的字面族**打印出来，用来判断：
//   1) 汉字在「衬线/无衬线」两种正文字体设置下是否真的不同；
//   2) 中文标点与汉字是否同一字体（跨字体标点宽度不一致 → 行末对不齐）；
//   3) 拉丁字母/数字是否总用正文字体而不是 CJK 字体里的拉丁字形；
//   4) 缺字（生僻字 / emoji）是否落到能显示的字面，而不是空白方块。
#include "../Render/SdlFont.h"
#include "../Render/RenderInterfaces.h"

#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace sdl = render::sdl_detail;

namespace {

struct Sample {
    const char* group;
    const char* text;   // UTF-8 单字符
};

struct Hit {
    bool covered = false;      // 该字面有对应字形（否则就是空白方块）
    bool fallback = false;     // 是否来自回退（不是 CSS 首族）
    std::string family;        // 实际命中字面的族名（FreeType family_name）
    std::string style;
};

std::uint32_t first_cp(const std::string& s) {
    if (s.empty()) return 0;
    const unsigned char c = static_cast<unsigned char>(s[0]);
    if (c < 0x80) return c;
    if ((c & 0xE0) == 0xC0 && s.size() >= 2)
        return ((c & 0x1Fu) << 6) | (static_cast<unsigned char>(s[1]) & 0x3Fu);
    if ((c & 0xF0) == 0xE0 && s.size() >= 3)
        return ((c & 0x0Fu) << 12) | ((static_cast<unsigned char>(s[1]) & 0x3Fu) << 6) |
               (static_cast<unsigned char>(s[2]) & 0x3Fu);
    if ((c & 0xF8) == 0xF0 && s.size() >= 4)
        return ((c & 0x07u) << 18) | ((static_cast<unsigned char>(s[1]) & 0x3Fu) << 12) |
               ((static_cast<unsigned char>(s[2]) & 0x3Fu) << 6) |
               (static_cast<unsigned char>(s[3]) & 0x3Fu);
    return c;
}

Hit probe(const sdl::SdlFontRec& rec, std::uint32_t cp) {
    Hit hit;
    std::lock_guard<std::recursive_mutex> lk(sdl::ft_mutex());
    FT_Face face = sdl::font_library().covering_face(rec, cp);
    if (!face) return hit;
    hit.fallback = (face != rec.base);
    hit.covered = FT_Get_Char_Index(face, cp) != 0;
    if (face->family_name) hit.family = face->family_name;
    if (face->style_name) hit.style = face->style_name;
    return hit;
}

int g_fail = 0;

void expect(bool ok, const char* what)
{
    if (ok) return;
    std::printf("[FAIL] %s\n", what);
    ++g_fail;
}

std::string face_name(FT_Face face)
{
    return (face && face->family_name) ? std::string(face->family_name) : std::string();
}

litehtml::uint_ptr make_font(render::IMetrics* m, const char* family, float px) {
    litehtml::font_description d;
    d.family = family;
    d.size = litehtml::pixel_t(px);
    d.weight = 400;
    d.style = litehtml::font_style_normal;
    litehtml::font_metrics fm{};
    return m->create_font(d, &fm);
}

} // namespace

int main() {
    const Sample samples[] = {
        { "hanzi      ", u8"\u4E2D" },          // 中
        { "hanzi2     ", u8"\u56FD" },          // 国
        { "cjk-punct  ", u8"\uFF0C" },          // ，全角逗号
        { "cjk-punct2 ", u8"\u3002" },          // 。句号
        { "cjk-quote  ", u8"\u300C" },          // 「
        { "cjk-ellip  ", u8"\u2026" },          // …
        { "cjk-dash   ", u8"\u2014" },          // —
        { "latin      ", "A" },
        { "latin-low  ", "a" },
        { "digit      ", "0" },
        { "greek      ", u8"\u03B1" },          // α
        { "cyrillic   ", u8"\u0414" },          // Д
        { "kana       ", u8"\u3042" },          // あ
        { "kana-kata  ", u8"\u30A2" },          // ア
        { "rare-hanzi ", u8"\U00020000" },      // 生僻字
        { "emoji      ", u8"\U0001F600" },      // 😀
    };

    struct Setting { const char* name; const char* family; };
    const Setting settings[] = {
        { "default  (Georgia,serif)", "\"Georgia\",serif" },
        { "sans     (Microsoft YaHei)", "Microsoft YaHei" },
        { "serif-cj (SimSun)", "SimSun" },
        { "sans-en  (Arial)", "Arial" },
    };

    auto metrics = render::create_metrics();

    // 标点宽度对照：同一段文字里「…/—」与「，。/」若来自不同字面，宽度口径就分裂。
    std::printf("== width@18px (bytes are UTF-8 literals)\n");
    for (const Setting& st : settings) {
        const litehtml::uint_ptr hw = make_font(metrics.get(), st.family, 18);
        const auto w = [&](const char* t) {
            return static_cast<int>(metrics->text_width(t, hw));
        };
        std::printf("  %-28s han=%d  comma=%d  period=%d  han2=%d\n",
                    st.name, w(u8"\u4E2D"), w(u8"\uFF0C"), w(u8"\u3002"), w(u8"\u4E2D\u56FD"));
        // 邻接判定：…/— 在中文上下文里应与汉字同宽（18/36），在英文上下文里保持西文宽度。
        std::printf("  %-28s ellipsis: zh-context=%d  en-context=%d | emdash2: zh=%d  en=%d\n",
                    "", w(u8"\u4E2D\u2026\u4E2D"), w("a\u2026a"),
                    w(u8"\u4E2D\u2014\u2014\u4E2D"), w("a\u2014\u2014a"));
        metrics->delete_font(hw);
    }

    // 上下文命中：同一标点在中文/英文两种上下文里必须落到不同字面（邻接判定的验收点）。
    std::printf("\n== segment faces (context)\n");
    for (const Setting& st : settings) {
        const litehtml::uint_ptr hc = make_font(metrics.get(), st.family, 18);
        const auto rec = sdl::lookup_font(hc);
        if (rec) {
            std::printf("  %-28s", st.name);
            for (const char* t : { u8"\u4E2D\u2026\u4E2D", u8"\u4E2D\u2014\u2014\u4E2D",
                                   u8"a\u2026a", u8"a\u2014\u2014a", u8"\u4E2D\u201C\u4E2D" }) {
                const auto segs = sdl::plan_segments(*rec, t, std::strlen(t));
                std::string desc;
                for (const auto& seg : segs) {
                    const char* fam = (seg.face && seg.face->family_name) ? seg.face->family_name : "?";
                    desc += '[';
                    desc += fam;
                    desc += ']';
                }
                std::printf("  %s", desc.c_str());
            }
            std::printf("\n");
        }
        metrics->delete_font(hc);
    }

    for (const Setting& st : settings) {
        const litehtml::uint_ptr h = make_font(metrics.get(), st.family, 18);
        const auto rec = sdl::lookup_font(h);
        if (!rec || !rec->base) { std::printf("%s: no face\n", st.name); continue; }
        std::printf("\n== %s  base='%s'\n", st.name,
                    rec->base->family_name ? rec->base->family_name : "?");
        for (const Sample& s : samples) {
            const Hit hit = probe(*rec, first_cp(s.text));
            std::printf("  %s U+%04X  face='%s'%s%s\n", s.group, first_cp(s.text),
                        hit.family.empty() ? "(none)" : hit.family.c_str(),
                        hit.fallback ? "  [fallback]" : "  [base]",
                        hit.covered ? "" : "  **NO GLYPH**");
        }
        metrics->delete_font(h);
    }
    // ---- 断言（诊断表之外的判据；关系口径，不锁具体字体名）----
    const auto face_at = [&](const char* family, const char* text, std::size_t byte) -> std::string {
        const litehtml::uint_ptr h = make_font(metrics.get(), family, 18);
        const auto rec = sdl::lookup_font(h);
        std::string fam;
        if (rec) {
            for (const auto& seg : sdl::plan_segments(*rec, text, std::strlen(text)))
                if (byte >= seg.begin && byte < seg.end) { fam = face_name(seg.face); break; }
        }
        metrics->delete_font(h);
        return fam;
    };

    std::printf("== assertions\n");
    // 汉字：回退必须真的按请求族选字面，衬线/无衬线两条设置不能落同一个字面。
    const std::string serif_han = face_at("\"Georgia\",serif", u8"\u4E2D", 0);
    const std::string sans_han = face_at("Arial", u8"\u4E2D", 0);
    expect(!serif_han.empty() && !sans_han.empty(), "汉字回退必须命中字面");
    expect(serif_han != sans_han, "serif / sans-serif 设置必须得到不同汉字字面");
    // 中文上下文：…/—/“ 跟随汉字字面；全角标点无条件跟随。
    expect(face_at("\"Georgia\",serif", u8"\u4E2D\u2026\u4E2D", 3) == serif_han,
           "中文上下文的 … 必须与汉字同字面");
    expect(face_at("\"Georgia\",serif", u8"\u4E2D\u2014\u2014\u4E2D", 3) == serif_han,
           "中文上下文的 — 必须与汉字同字面");
    expect(face_at("\"Georgia\",serif", u8"\u4E2D\u201C\u4E2D", 3) == serif_han,
           "中文上下文的 “ 必须与汉字同字面");
    expect(face_at("Arial", u8"\u4E2D\uFF0C\u4E2D", 3) == sans_han, "全角逗号必须与汉字同字面");
    // 反向用例：英文上下文与「孤立标点」必须留在西文正文字体，不能被强制成汉字字面。
    const std::string georgia = face_at("\"Georgia\",serif", "a", 0);
    expect(!georgia.empty(), "西文正文字面必须命中");
    expect(face_at("\"Georgia\",serif", u8"a\u2026a", 1) == georgia,
           "英文上下文的 … 必须留在西文正文字体");
    expect(face_at("\"Georgia\",serif", u8"a\u2014\u2014a", 1) == georgia,
           "英文上下文的 — 必须留在西文正文字体");
    expect(face_at("\"Georgia\",serif", u8"\u2026", 0) == georgia,
           "无邻接的孤立 … 必须留在西文正文字体");

    // 不许有空白方块：中文/假名/生僻字必须都有字形（回退不许把缺字当命中）。
    for (const Setting& st : settings) {
        const litehtml::uint_ptr h = make_font(metrics.get(), st.family, 18);
        const auto rec = sdl::lookup_font(h);
        if (rec) {
            for (const Sample& s : samples) {
                const std::uint32_t cp = first_cp(s.text);
                if (cp == 0x1F600) continue;   // emoji 覆盖面取决于机器，只作诊断
                if (!probe(*rec, cp).covered) {
                    const std::string what = std::string("缺字：") + st.name + " " + s.group;
                    expect(false, what.c_str());
                }
            }
        }
        metrics->delete_font(h);
    }

    // ---- 句读墨迹框审计（竖排③的判据来源）----
    // 竖排把标点墨迹摆到字框右上要靠这个 ink 框反解位移，所以它必须是**真实轮廓墨迹**：
    //   a) 不许是整格——带内嵌点阵的字面（MingLiU 等）在默认加载下返回整格 metrics，
    //      看起来与 .notdef 的方框一模一样，据此定位等于按一个不存在的墨迹平移；
    //   b) 全角空格（U+3000）本就没有墨迹，必须判「量不到」——它若还有四边齐全的 ink，
    //      立刻红，这是防 .notdef 回潮的反向判据。
    {
        const float px = 18.0f;
        struct InkCase { const char* name; std::uint32_t cp; bool expect_ink; };
        const InkCase inkCases[] = {
            { "。", 0x3002, true }, { "，", 0xFF0C, true }, { "：", 0xFF1A, true },
            { "、", 0x3001, true }, { "「", 0x300C, true }, { "…", 0x2026, true },
            { "全角空格", 0x3000, false },
        };
        for (const Setting& st : settings) {
            const litehtml::uint_ptr h = make_font(metrics.get(), st.family, px);
            const auto rec = sdl::lookup_font(h);
            if (rec) {
                for (const InkCase& c : inkCases) {
                    const FT_Face face = sdl::font_library().covering_face(*rec, c.cp);
                    const FT_UInt gid = face ? sdl::char_index(face, c.cp) : 0;
                    float l = 0, t = 0, r = 0, b = 0;
                    const bool got = gid != 0 &&
                                     sdl::glyph_ink_box(face, gid, px, &l, &t, &r, &b);
                    const float w = got ? (r - l) : 0.0f;
                    const float hgt = got ? (b - t) : 0.0f;
                    std::printf("  ink %-10s U+%04X gid=%u got=%d box=%.1f,%.1f,%.1f,%.1f  %s\n",
                                c.name, c.cp, static_cast<unsigned>(gid), got ? 1 : 0,
                                l, t, r, b, st.name);
                    if (c.expect_ink) {
                        const std::string what = std::string("标点墨迹框必须量到真实轮廓：") +
                                                 c.name + " " + st.name;
                        expect(got, what.c_str());
                        // .notdef / 点阵 strike 的特征是**宽高都顶满 em 的方框**。
                        // 只判这个签名：全高标点（「 这类开括号）本来就跨升部到降部，
                        // 高度接近 em 是正常字形，按「高 < 0.9em」判会把它误判成缺字。
                        const std::string what2 =
                            std::string("标点墨迹框不许是整格（.notdef 签名）：") + c.name + " " +
                            st.name;
                        const bool full_cell = got && w > px * 0.92f && hgt > px * 0.92f;
                        expect(!full_cell, what2.c_str());
                        const std::string what3 =
                            std::string("标点墨迹框必须落在字身内：") + c.name + " " + st.name;
                        expect(got && w > 0.0f && hgt > 0.0f, what3.c_str());
                    } else {
                        const std::string what = std::string("无墨迹字形必须判量不到：") +
                                                 c.name + " " + st.name;
                        expect(!got, what.c_str());
                    }
                }
            }
            metrics->delete_font(h);
        }
    }

    std::printf("test_font_fallback: %s（失败 %d）\n", g_fail ? "FAILED" : "OK", g_fail);
    return g_fail ? 1 : 0;
}
