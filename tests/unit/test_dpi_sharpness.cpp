// ============================================================
// test_dpi_sharpness.cpp —— 125% 下字形必须是「按设备像素栅格化」，不是「逻辑像素放大」
//
// 背景：曾有推断认为 `SdlCompatDraw.cpp` 的 font_pixel_size() 只算 pt*96/72、不含
// 显示缩放，所以 125% 下文字会糊。实测证伪：绘制侧在 draw_text 里乘了
// canvas->curScale()，阅读画布侧乘的是 rec->size * ky。
//
// 判据（同一段文字，三条互相独立）：
//   1) 16px@1.25 的墨量与**原生 20px@1.00** 相同（±2%）——说明光栅化用的是设备
//      ppem。若先把 16px 的字形图放大 1.25 倍，墨量会偏低且边缘摊开；
//   2) 16px@1.25 的过渡列（0<覆盖<255）不多于 16px@1.00 —— 放大一定让过渡列变多；
//   3) 墨量随 dsf 单调递增（排除「raster_scale 没生效」）。
// 覆盖 = 列上所有像素（255-min(R,G,B)）之和；核心列 = 覆盖≥0.5 像素高的列。
// ============================================================
#include "../Render/SdlBackend.h"
#include "../Render/SdlMetrics.h"
#include "../Render/FontConfig.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

static int g_fail = 0;
static int g_pass = 0;

static void check(bool ok, const std::string& what)
{
    if (ok) { std::printf("[PASS] %s\n", what.c_str()); ++g_pass; }
    else    { std::printf("[FAIL] %s\n", what.c_str()); ++g_fail; }
}

struct Profile {
    double ink = 0.0;   // 总墨量（列覆盖和 / 255）
    int core = 0;       // 核心列：一列上墨超过半个像素高
    int ramp = 0;       // 过渡列：有墨但不满半个像素高
};

static Profile run(float cssSize, float scale)
{
    Profile p;
    auto metrics = render::create_sdl_metrics();
    litehtml::font_description desc;
    desc.size = cssSize;
    desc.weight = 400;
    desc.style = litehtml::font_style_normal;
    litehtml::font_metrics fm{};
    const litehtml::uint_ptr h = metrics->create_font(desc, &fm);
    if (!h) return p;
    const int cssW = 60, cssH = 40;
    const int w = static_cast<int>(std::lround(cssW * scale));
    const int hh = static_cast<int>(std::lround(cssH * scale));
    if (auto rt = render::create_sdl_target(w, hh)) {
        rt->begin(w, hh);
        rt->clear_background(litehtml::web_color{ 255, 255, 255, 255 });
        rt->set_raster_scale(scale, scale);
        litehtml::position pos(2.0f, 2.0f, static_cast<float>(cssW), 24.0f);
        rt->draw_text(h, "lll", litehtml::web_color{ 0, 0, 0, 255 }, pos);
        const auto& px = rt->rgba();
        std::vector<int> colCov(static_cast<size_t>(w), 0);
        for (int y = 0; y < hh; ++y)
            for (int x = 0; x < w; ++x) {
                const std::uint8_t* q = &px[(static_cast<size_t>(y) * w + x) * 4];
                const int cov = 255 - static_cast<int>(std::min({ q[0], q[1], q[2] }));
                if (cov > 0) colCov[static_cast<size_t>(x)] += cov;
            }
        for (int x = 0; x < w; ++x) {
            const int c = colCov[static_cast<size_t>(x)];
            if (c <= 0) continue;
            p.ink += c / 255.0;
            if (c / 255.0 >= 0.5) ++p.core;
            else ++p.ramp;
        }
    }
    metrics->delete_font(h);
    return p;
}

int main()
{
    render::configure_fontconfig({ render::kDefaultFontDir }, {});

    const Profile p100  = run(16.0f, 1.0f);
    const Profile p125  = run(16.0f, 1.25f);
    const Profile p150  = run(16.0f, 1.5f);
    const Profile ref20  = run(20.0f, 1.0f);   // 16×1.25 的设备字号参照

    std::printf("16px@1.00 ink=%.2f core=%d ramp=%d\n", p100.ink, p100.core, p100.ramp);
    std::printf("16px@1.25 ink=%.2f core=%d ramp=%d\n", p125.ink, p125.core, p125.ramp);
    std::printf("16px@1.50 ink=%.2f core=%d ramp=%d\n", p150.ink, p150.core, p150.ramp);
    std::printf("20px@1.00 ink=%.2f core=%d ramp=%d（设备字号参照）\n", ref20.ink, ref20.core, ref20.ramp);

    // 禁止空断言：先证明字形真的被栅格化出来
    check(p100.ink > 10.0 && p125.ink > 10.0 && ref20.ink > 10.0,
          "字形真的被测量（三者墨量 > 10）");
    check(p125.core >= p100.core, "125% 的核心列不少于 100%（字号变大）");

    const double rel = std::fabs(p125.ink - ref20.ink) / std::max(1.0, ref20.ink);
    char buf[192];
    std::snprintf(buf, sizeof(buf),
                  "16px@1.25 墨量 == 原生 20px@1.00（%.2f vs %.2f，相对差 %.3f%%）",
                  p125.ink, ref20.ink, rel * 100.0);
    check(rel <= 0.02, buf);

    std::snprintf(buf, sizeof(buf),
                  "125%% 过渡列不多于 100%%（%d vs %d）：排除「逻辑像素放大」", p125.ramp, p100.ramp);
    check(p125.ramp <= p100.ramp, buf);

    check(p150.ink > p125.ink && p125.ink > p100.ink, "墨量随 dsf 单调递增（raster_scale 生效）");

    if (g_fail) {
        std::printf("test_dpi_sharpness: %d FAILED\n", g_fail);
        return 1;
    }
    std::printf("test_dpi_sharpness: %d checks passed\n", g_pass);
    return 0;
}
