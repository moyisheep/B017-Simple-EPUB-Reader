// test_math_font.cpp —— 数学字体（STIX General）真的参与绘制的回归 guard。
//
// 背景：STIX 只以「内存字面」加载（FT_New_Memory_Face），从不注册进 fontconfig；而
// fontconfig 对不存在的族名永不失败，永远返回最佳猜测（= 系统正文字体）。一旦
// SdlMetrics::create_font 的「STIXGeneral 族名直通」失效，公式会静默换成正文
// 字体，没有任何报错、没有任何日志。本用例断言三件事：
//   1) 四样式 STIX 字面加载成功（部署缺失要直接红，而不是静默回退）；
//   2) family="STIXGeneral" 的字体句柄解析到同一个 STIX 字面（直通未断）；
//   3) 同一字符在 STIX 与正文字面上 advance/位图不同（真的换了字面，不是别名）。
#include "../Engine/MathLayout.h"
#include "../Render/SdlFont.h"
#include "../Render/RenderInterfaces.h"

#include <cmath>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

namespace sdl = render::sdl_detail;

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

namespace {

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

// 按绘制路径取字形：plan_segments 选出真正覆盖该码点的字面，再取缓存位图。
struct Shape {
    FT_Face face = nullptr;
    float advance = 0.0f;
    int width = 0, rows = 0;
    std::vector<std::uint8_t> bitmap;
    bool valid = false;
};

Shape shape_of(const sdl::SdlFontRec& rec, const std::string& text) {
    Shape out;
    std::lock_guard<std::recursive_mutex> lk(sdl::ft_mutex());
    const auto segs = sdl::plan_segments(rec, text.data(), text.size());
    if (segs.empty()) return out;
    out.face = segs.front().face;
    if (!out.face) return out;
    const FT_UInt glyph = FT_Get_Char_Index(out.face, first_cp(text));
    const sdl::CachedGlyph* g = sdl::get_glyph(out.face, glyph, rec.size);
    if (!g) return out;
    out.advance = g->advance_x;
    out.width = g->width;
    out.rows = g->rows;
    out.bitmap = g->bitmap;
    out.valid = g->valid;
    return out;
}

bool bitmap_differs(const Shape& a, const Shape& b) {
    return a.width != b.width || a.rows != b.rows || a.bitmap != b.bitmap;
}

} // namespace

int main() {
    // 1) 四样式字面：部署缺失（exe_dir/fonts 无 STIX）在第一步就失败。
    CHECK(sdl::math_font_available());
    FT_Face faces[2][2] = {{nullptr}};
    for (int b = 0; b < 2; ++b) {
        for (int i = 0; i < 2; ++i) {
            faces[b][i] = sdl::math_face(b != 0, i != 0);
            CHECK(faces[b][i] != nullptr);
        }
    }
    if (!faces[0][0]) {
        std::printf("test_math_font: 缺 exe_dir/fonts/STIXGeneral-*.otf，先确认部署\n");
        return 1;
    }

    auto metrics = render::create_metrics();
    auto make_font = [&](const char* family, bool bold, bool italic) {
        litehtml::font_description d;
        d.family = family;
        d.size = 20;
        d.weight = bold ? 700 : 400;
        d.style = italic ? litehtml::font_style_italic : litehtml::font_style_normal;
        litehtml::font_metrics fm{};
        return metrics->create_font(d, &fm);
    };

    // 2) 族名直通：四样式都必须落到对应的 STIX 字面（不是系统正文字体）。
    {
        const litehtml::uint_ptr h[2][2] = {
            { make_font("STIXGeneral", false, false), make_font("STIXGeneral", false, true) },
            { make_font("STIXGeneral", true, false), make_font("STIXGeneral", true, true) },
        };
        for (int b = 0; b < 2; ++b) {
            for (int i = 0; i < 2; ++i) {
                const sdl::SdlFontRec* rec = sdl::lookup_font(h[b][i]);
                CHECK(rec != nullptr);
                if (rec) CHECK(rec->base == faces[b][i]);
                metrics->delete_font(h[b][i]);
            }
        }
    }

    // 3) 字形差异：STIX 与正文字面在同一字符上必须不同（advance 或位图）。
    {
        const litehtml::uint_ptr stix_h = make_font("STIXGeneral", false, false);
        const litehtml::uint_ptr body_h = make_font("", false, false);
        const sdl::SdlFontRec* stix = sdl::lookup_font(stix_h);
        const sdl::SdlFontRec* body = sdl::lookup_font(body_h);
        CHECK(stix != nullptr && stix->base == faces[0][0]);
        CHECK(body != nullptr && body->base != nullptr);
        if (body) CHECK(body->base != faces[0][0]);

        if (stix && body && body->base) {
            struct Sample { const char* name; const char* utf8; bool require_bitmap; };
            const Sample samples[] = {
                { "x", "x", true },
                { "U+2211 sum", "\xE2\x88\x91", false },
                { "U+221A radical", "\xE2\x88\x9A", false },
                { "U+222B integral", "\xE2\x88\xAB", false },
                { "U+03B1 alpha", "\xCE\xB1", false },
            };
            for (const Sample& s : samples) {
                const Shape a = shape_of(*stix, s.utf8);
                const Shape b = shape_of(*body, s.utf8);
                CHECK(a.valid);
                CHECK(a.face == faces[0][0]);
                if (!a.valid || !b.valid) continue;
                const bool advance_differs = std::fabs(a.advance - b.advance) > 0.01f;
                const bool glyph_differs = bitmap_differs(a, b);
                if (!advance_differs && !glyph_differs)
                    std::printf("  same metrics for %s (adv=%.2f)\n", s.name, a.advance);
                CHECK(advance_differs || glyph_differs);
                if (s.require_bitmap) CHECK(glyph_differs);
            }
        }
        metrics->delete_font(stix_h);
        metrics->delete_font(body_h);
    }

    // 4) 排版口径与字面落点一致：单字符 mi 斜体（STIX-Italic），mn/mo/多字符 mi 直立。
    {
        const auto mi = srmath::layout_mathml("<math><mi>x</mi></math>");
        CHECK(mi.ok && !mi.ops.empty() && mi.ops[0].italic);
        const auto mn = srmath::layout_mathml("<math><mn>2</mn></math>");
        CHECK(mn.ok && !mn.ops.empty() && !mn.ops[0].italic);
        const auto mo = srmath::layout_mathml("<math><mo>+</mo></math>");
        CHECK(mo.ok && !mo.ops.empty() && !mo.ops[0].italic);
        const auto word = srmath::layout_mathml("<math><mi>sin</mi></math>");
        CHECK(word.ok && !word.ops.empty() && !word.ops[0].italic);

        if (mi.ok && !mi.ops.empty()) {
            const litehtml::uint_ptr h = make_font("STIXGeneral", mi.ops[0].bold, mi.ops[0].italic);
            const sdl::SdlFontRec* rec = sdl::lookup_font(h);
            CHECK(rec != nullptr && rec->base == faces[0][1]);
            metrics->delete_font(h);
        }
    }

    if (g_fail == 0) std::printf("test_math_font: OK\n");
    else std::printf("test_math_font: %d FAIL\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
