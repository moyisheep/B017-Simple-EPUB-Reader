// ============================================================
// test_text_advance_match.cpp —— P0 回归守卫：绘制步进与版式宽同源
//
// 背景：版式盒宽来自 text_width → shape_width（HarfBuzz，线性 advance），
// 而绘制曾用 FT_LOAD_RENDER 后的整像素 advance。当 css×dsf 非整数时两者
// 按 1/css 系统性错开（125% 下 11px 每行末端 +1.8%，600px 版心最多 30 设备
// 像素），并让选区/命中几何与字形沿行累进错开。修法是绘制侧改用同一份线性
// advance × 光栅缩放，本测试锁住该契约：
//     draw_advance_sum(text, scale) == text_width(text) × scale   （±舍入）
// 覆盖：多字号 × 五档 dsf × 中文/拉丁/中英混排。
// ============================================================
#include "../Render/SdlBackend.h"
#include "../Render/SdlMetrics.h"
#include "../Render/FontConfig.h"

#include <cmath>
#include <cstring>
#include <algorithm>
#include <iostream>
#include <string>
#include <vector>

static int g_fail = 0;
static int g_pass = 0;

static void check(bool ok, const std::string& what)
{
    if (ok) { std::cout << "[PASS] " << what << "\n"; ++g_pass; }
    else    { std::cout << "[FAIL] " << what << "\n"; ++g_fail; }
}

int main()
{
    // 字体目录显式给系统字体（空 dirs 在无 fontconfig 配置的机器上匹配不到任何字面，
    // 会让 text_width 恒 0 —— 那样这条断言会静默变成 0==0）。
    render::configure_fontconfig({ render::kDefaultFontDir }, {});
    auto metrics = render::create_sdl_metrics();
    if (!metrics) { std::cout << "[FAIL] create_sdl_metrics\n"; return 1; }

    const std::vector<std::string> samples = {
        u8"\u8fd9\u662f\u4e00\u4e2a\u7528\u4e8e\u6d4b\u8bd5\u4e2d\u6587\u6b63\u6587\u884c\u5bbd\u7684\u53e5\u5b50\u3002", // 中文
        "The quick brown fox jumps over the lazy dog.",                                  // 拉丁
        u8"\u7b2c 3 \u7ae0 \u2014\u2014 He said \"hi\".",                                  // 混排
    };
    const float sizes[] = { 11.0f, 12.0f, 14.0f, 16.0f, 18.0f, 24.0f };
    const float scales[] = { 1.0f, 1.25f, 1.5f, 1.75f, 2.0f };

    for (float size : sizes) {
        litehtml::font_description desc;
        desc.size = size;
        desc.weight = 400;
        desc.style = litehtml::font_style_normal;
        litehtml::font_metrics fm{};
        const litehtml::uint_ptr h = metrics->create_font(desc, &fm);
        check(h != 0, "create_font size=" + std::to_string(size));
        if (!h) continue;
        // 字面必须真的解析到：否则 text_width 全 0，断言会退化成 0==0。
        check(static_cast<float>(metrics->text_width("A", h)) > 0.0f,
              "字体解析到实字面 size=" + std::to_string(size));

        for (const std::string& text : samples) {
            const float box_css = static_cast<float>(metrics->text_width(text.c_str(), h));
            float previous = -1.0f;
            bool monotonic = true;
            for (float scale : scales) {
                const float drawn = render::draw_advance_sum(h, text.c_str(), scale);
                const float expect = box_css * scale;
                // HarfBuzz 用 26.6 定点：逐字形最多 1/64 px 的舍入，按字数累加。
                const float glyphs = static_cast<float>(std::strlen(text.c_str()));
                const float tol = 0.05f + 0.02f * glyphs;
                char buf[192];
                std::snprintf(buf, sizeof(buf),
                    "css=%.0fpx dsf=%.2f len=%zu: drawn=%.3f expect=%.3f diff=%.3f tol=%.3f",
                    size, scale, text.size(), drawn, expect, drawn - expect, tol);
                check(std::fabs(drawn - expect) <= tol, buf);
                if (previous >= 0.0f && drawn <= previous) monotonic = false;
                previous = drawn;
            }
            check(monotonic, "绘制宽随 dsf 单调递增 (css=" + std::to_string(size) + ")");
        }
        metrics->delete_font(h);
    }

    // ------------------------------------------------------------
    // 像素层：同一行在 100% 与 125% 下的墨迹宽度必须成 1.25 比（±2 设备 px，含两端
    // 各 1px 取整）。版式层（text_width）在 P0 里没动，所以这条像素断言就是「盒宽与
    // 字形宽一致」的直接证据：修复前 CJK 在 125% 会偏 ±1.8%~3%（600px 版心 10~27 设备 px）。
    // ------------------------------------------------------------
    {
        litehtml::font_description desc;
        desc.size = 14.0f;
        desc.weight = 400;
        desc.style = litehtml::font_style_normal;
        litehtml::font_metrics fm{};
        const litehtml::uint_ptr h = metrics->create_font(desc, &fm);
        check(h != 0, "pixel create_font 14px");
        if (h) {
            const std::string line =
                u8"\u8fd9\u662f\u4e00\u884c\u7528\u4e8e\u78c5\u5b9a\u58a8\u8ff9\u5bbd\u5ea6\u7684\u6b63\u6587\u3002";
            auto ink_extent = [&](float raster_scale, int* extent_w, int* top_px) {
                const int css_w = 400, css_h = 40;
                const int w = static_cast<int>(std::lround(static_cast<float>(css_w) * raster_scale));
                const int hh = static_cast<int>(std::lround(static_cast<float>(css_h) * raster_scale));
                auto rt = render::create_sdl_target(w, hh);
                if (!rt) return false;
                rt->begin(w, hh);
                rt->clear_background(litehtml::web_color{ 255, 255, 255, 255 });
                rt->set_raster_scale(raster_scale, raster_scale);
                litehtml::position pos(2.0f, 2.0f, static_cast<float>(css_w), 24.0f);
                rt->draw_text(h, line.c_str(), litehtml::web_color{ 0, 0, 0, 255 }, pos);
                const auto& px = rt->rgba();
                int x0 = w, x1 = -1, y0 = hh;
                for (int y = 0; y < hh; ++y)
                    for (int x = 0; x < w; ++x) {
                        const std::uint8_t* p = &px[(static_cast<std::size_t>(y) * w + x) * 4];
                        if (p[0] < 200 || p[1] < 200 || p[2] < 200) {
                            x0 = std::min(x0, x); x1 = std::max(x1, x);
                            y0 = std::min(y0, y);
                        }
                    }
                if (x1 < 0) return false;
                *extent_w = x1 - x0 + 1;
                *top_px = y0;
                return true;
            };
            int w100 = 0, top100 = 0, w125 = 0, top125 = 0;
            check(ink_extent(1.0f, &w100, &top100), "ink 100%");
            check(ink_extent(1.25f, &w125, &top125), "ink 125%");
            char buf[192];
            std::snprintf(buf, sizeof(buf), "墨迹宽 100%%=%d 125%%=%d 期望≈%.1f 差=%.1f",
                          w100, w125, static_cast<double>(w100) * 1.25,
                          static_cast<double>(w125) - static_cast<double>(w100) * 1.25);
            check(w100 > 0 && std::fabs(static_cast<double>(w125) -
                                        static_cast<double>(w100) * 1.25) <= 2.0, buf);
            metrics->delete_font(h);
        }
    }

    std::cout << "\n" << g_pass << " passed, " << g_fail << " failed\n";
    return g_fail == 0 ? 0 : 1;
}
