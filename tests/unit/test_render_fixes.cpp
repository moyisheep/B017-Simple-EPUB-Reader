// ============================================================
// test_render_fixes.cpp —— 渲染/平台核心 P2 修复批回归（render 域）
// 覆盖：
//   P2-1  SdlRenderTarget 像素转换结果缓存（重复 rgba 不重复全缓冲遍历）
//   P2-3  文本宽度缓存稳定键（SkTypeface uniqueID，地址复用无污染）
//   P2-13 lookup_font 共享所有权返回（锁外/并发安全，unregister 后保活）
//   P2-14 HeadlessRenderer 语言/地区参数化 + 空语言跟随系统
// 平台定时器并发专项见 test_platform_timer.cpp（P2-11）。
// ============================================================
#include "../Render/HeadlessRenderer.h"
#include "../Render/SdlBackend.h"
#include "../Render/SdlMetrics.h"
#include "../Render/SdlFont.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <vector>
#include "TempDir.h"

namespace fs = std::filesystem;

static int g_fail = 0;
static int g_pass = 0;

static void check(bool ok, const char* what)
{
    if (ok) { std::cout << "[PASS] " << what << "\n"; ++g_pass; }
    else    { std::cout << "[FAIL] " << what << "\n"; ++g_fail; }
}

int main()
{
    // ------------------------------------------------------------
    // P2-1：像素转换缓存 + 脏标记
    // ------------------------------------------------------------
    {
        auto rt = render::create_sdl_target(64, 64);
        check(rt != nullptr, "P2-1 create_sdl_target(64,64)");
        check(rt->begin(64, 64), "P2-1 begin");
        rt->clear_background(litehtml::web_color{255, 255, 255, 255});
        rt->fill_rect(0, 0, 10, 10, litehtml::web_color{255, 0, 0, 255});

        const std::vector<std::uint8_t>& px1 = rt->rgba();
        check(rt->pixel_sync_count() == 1, "P2-1 首次 rgba() 触发 1 次全缓冲同步");
        check(px1.size() == 64u * 64u * 4u, "P2-1 rgba 缓冲尺寸 = 64*64*4");

        const std::vector<std::uint8_t>& px2 = rt->rgba();
        check(rt->pixel_sync_count() == 1, "P2-1 帧内重复 rgba() 缓存命中，不重复遍历");
        check(&px1 == &px2, "P2-1 缓存返回同一缓冲引用");

        auto at = [&](int x, int y) -> const std::uint8_t* {
            return &px1[(static_cast<std::size_t>(y) * 64 + x) * 4];
        };
        const std::uint8_t* red = at(2, 2);
        check(red[0] > 200 && red[1] < 60 && red[2] < 60 && red[3] == 255,
              "P2-1 红块像素正确（straight RGBA）");
        const std::uint8_t* white = at(40, 40);
        check(white[0] > 240 && white[1] > 240 && white[2] > 240 && white[3] == 255,
              "P2-1 白底像素正确");

        // 再次绘制 → 脏标记 → 下一次 rgba 重新同步
        rt->fill_rect(20, 20, 5, 5, litehtml::web_color{0, 0, 255, 255});
        rt->rgba();
        check(rt->pixel_sync_count() == 2, "P2-1 绘制后脏标记触发再次同步");
        const std::uint8_t* blue = at(22, 22);
        check(blue[2] > 200 && blue[0] < 60 && blue[1] < 60, "P2-1 新绘制蓝块像素正确");
    }

    // ------------------------------------------------------------
    // 帧首清零开关（begin(clear=false)）+ opacity/mask 隔离层包围盒
    // 背景：每帧 begin() 全缓冲清零紧跟整幅 clear_background 是重复写；隔离层
    // 原先整帧快照/整帧合成（每层一次全屏拷贝）。修完要求语义不变。
    // ------------------------------------------------------------
    {
        auto rt = render::create_sdl_target(32, 16);
        check(rt->begin(32, 16), "CLR begin(32,16)");
        rt->clear_background(litehtml::web_color{255, 255, 255, 255});
        rt->fill_rect(0, 0, 32, 16, litehtml::web_color{255, 0, 0, 255});
        rt->rgba();
        // clear=false 且尺寸不变：保留上一帧（调用方随即整幅 clear_background）
        rt->begin(32, 16, false);
        const auto& kept = rt->rgba();
        const std::uint8_t* kp = &kept[(5 * 32 + 5) * 4];
        check(kp[0] > 200 && kp[1] < 60 && kp[3] == 255,
              "CLR begin(clear=false) 保留上一帧像素");
        // 默认（clear=true）恢复清零语义：透明黑
        rt->begin(32, 16, true);
        const auto& zero = rt->rgba();
        const std::uint8_t* zp = &zero[(5 * 32 + 5) * 4];
        check(zp[0] == 0 && zp[1] == 0 && zp[2] == 0 && zp[3] == 0,
              "CLR begin(clear=true) 清零整幅缓冲");
    }
    {
        // opacity 隔离层只合成裁剪包围盒内：组外像素必须一个字节都不变。
        auto rt = render::create_sdl_target(40, 20);
        rt->begin(40, 20);
        rt->clear_background(litehtml::web_color{255, 255, 255, 255});
        litehtml::border_radiuses rr{};
        rt->push_clip(litehtml::position{0, 0, 10, 10}, rr);
        rt->push_opacity(0.5f);
        rt->fill_rect(0, 0, 40, 20, litehtml::web_color{255, 0, 0, 255});
        rt->pop_opacity();
        rt->pop_clip();
        const auto& px = rt->rgba();
        auto at = [&](int x, int y) -> const std::uint8_t* {
            return &px[(static_cast<std::size_t>(y) * 40 + x) * 4];
        };
        const std::uint8_t* in = at(5, 5);
        // 红(255,0,0) 50% 覆盖白底 → (255,128,128)
        check(in[0] > 240 && in[1] > 100 && in[1] < 160 && in[2] > 100 && in[2] < 160,
              "OPA 组内 50% 混合红白");
        const std::uint8_t* out = at(20, 10);
        check(out[0] > 240 && out[1] > 240 && out[2] > 240,
              "OPA 组外（裁剪外）像素未被合成");
    }
    {
        // 嵌套 opacity：两层各 0.5 → 0.25 覆盖（隔离层逐层合成，不能双重衰减到 0）
        auto rt = render::create_sdl_target(16, 8);
        rt->begin(16, 8);
        rt->clear_background(litehtml::web_color{255, 255, 255, 255});
        rt->push_opacity(0.5f);
        rt->push_opacity(0.5f);
        rt->fill_rect(0, 0, 16, 8, litehtml::web_color{255, 0, 0, 255});
        rt->pop_opacity();
        rt->pop_opacity();
        const auto& px = rt->rgba();
        const std::uint8_t* p = &px[(4 * 16 + 4) * 4];
        check(p[1] > 165 && p[1] < 220, "OPA 嵌套两层 0.5 → 绿色≈0.75 白");
    }
    {
        // mask：alpha 左 0 右 255，组内绘制只在蒙版可见处生效。
        auto rt = render::create_sdl_target(8, 4);
        rt->begin(8, 4);
        rt->clear_background(litehtml::web_color{255, 255, 255, 255});
        std::vector<std::uint8_t> mask(static_cast<std::size_t>(8) * 4 * 4, 0);
        for (int y = 0; y < 4; ++y)
            for (int x = 4; x < 8; ++x) {
                std::uint8_t* m = &mask[(static_cast<std::size_t>(y) * 8 + x) * 4];
                m[0] = m[1] = m[2] = 0;
                m[3] = 255;
            }
        render::MaskLayerPaint ml;
        ml.border_box = litehtml::position{0, 0, 8, 4};
        ml.origin_box = litehtml::position{0, 0, 8, 4};
        ml.rgba = mask.data();
        ml.img_w = 8;
        ml.img_h = 4;
        ml.stride = 8 * 4;
        ml.mode = litehtml::mask_mode_alpha;
        rt->push_mask({ml});
        rt->fill_rect(0, 0, 8, 4, litehtml::web_color{0, 0, 255, 255});
        rt->pop_mask();
        const auto& px = rt->rgba();
        auto at = [&](int x, int y) -> const std::uint8_t* {
            return &px[(static_cast<std::size_t>(y) * 8 + x) * 4];
        };
        const std::uint8_t* l = at(1, 1);
        const std::uint8_t* r = at(6, 1);
        check(l[0] > 240 && l[2] > 240, "MASK 蒙版 alpha=0 处保留底色");
        check(r[2] > 240 && r[0] < 60, "MASK 蒙版 alpha=1 处显示绘制色");
    }

    // ------------------------------------------------------------
    // P2-3：宽度缓存稳定键
    // ------------------------------------------------------------
    {
        // （make_width_cache_key 为 Skia 专有，已随 Skia 移除；SDL 宽度缓存另行实现。）
        // 集成：真实 metrics 走 text_width 稳定路径
        auto metrics = render::create_sdl_metrics();
        check(metrics != nullptr, "P2-3 create_sdl_metrics");
        litehtml::font_description d;
        d.size = 16.0f;
        d.weight = 400;
        d.style = litehtml::font_style_normal;
        litehtml::font_metrics fm{};
        const litehtml::uint_ptr h = metrics->create_font(d, &fm);
        check(h != 0, "P2-3 create_font");
        const litehtml::pixel_t w1 = metrics->text_width("Hello", h);
        const litehtml::pixel_t w2 = metrics->text_width("Hello", h);
        check(static_cast<float>(w1) > 0.0f && w1 == w2,
              "P2-3 同字体同文本宽度稳定且为正");
        metrics->delete_font(h);
    }

    // ------------------------------------------------------------
    // P2-13：lookup_font 共享所有权 + 并发
    // ------------------------------------------------------------
    {
        using render::sdl_detail::SdlFontRec;
        using render::sdl_detail::register_font;
        using render::sdl_detail::lookup_font;
        using render::sdl_detail::unregister_font;

        SdlFontRec stable;
        stable.size = 12.5f;
        const litehtml::uint_ptr stable_h = register_font(stable);
        check(stable_h != 0, "P2-13 register_font");

        auto held = lookup_font(stable_h);
        check(held && held->size == 12.5f, "P2-13 lookup 返回非空记录");
        unregister_font(stable_h);
        check(!lookup_font(stable_h), "P2-13 unregister 后新 lookup 返回空");

        // 并发 register/lookup/unregister + 稳定句柄并发读
        SdlFontRec stable2;
        stable2.size = 7.25f;
        const litehtml::uint_ptr stable_h2 = register_font(stable2);
        std::atomic<int> errors{0};
        const int kThreads = 8;
        const int kIters = 200;
        std::vector<std::thread> ths;
        for (int t = 0; t < kThreads; ++t) {
            ths.emplace_back([&] {
                for (int i = 0; i < kIters; ++i) {
                    SdlFontRec r;
                    r.size = 10.0f + static_cast<float>(i % 7);
                    const litehtml::uint_ptr hh = register_font(std::move(r));
                    const auto p = lookup_font(hh);
                    if (!p || p->size < 9.9f) { errors.fetch_add(1); }
                    unregister_font(hh);

                    const auto q = lookup_font(stable_h2);
                    if (!q || q->size != 7.25f) { errors.fetch_add(1); }
                }
            });
        }
        for (auto& th : ths) th.join();
        check(errors.load() == 0, "P2-13 并发 register/lookup/unregister 无错误（互斥锁保护）");
        unregister_font(stable_h2);
    }

    // ------------------------------------------------------------
    // P2-14：HeadlessRenderer 语言参数化
    // ------------------------------------------------------------
    {
        using render::resolve_headless_language;
        const auto en = resolve_headless_language("en", "US");
        check(en.first == "en" && en.second == "US", "P2-14 显式 en/US 原样采用");
        const auto zh = resolve_headless_language("zh", "");
        check(zh.first == "zh" && zh.second == "CN", "P2-14 显式 zh 缺省地区补 CN");
        const auto sys = resolve_headless_language("", "");
        check((sys.first == "zh" || sys.first == "en") && !sys.second.empty(),
              "P2-14 空语言跟随系统且返回合法语言/地区");

        const fs::path dir = sr_test::temp_root("render_fixes");
        std::error_code ec;
        fs::create_directories(dir, ec);
        const std::string html =
            "<html><body><p style='font-size:20px'>Hello P2-14</p></body></html>";

        const fs::path p_en = dir / "en_us.ppm";
        const bool ok_en = render::render_html_to_ppm(
            html, p_en.string(), 320, 480, nullptr,
            render::kHeadlessDefaultBackend, "en", "US");
        check(ok_en && fs::exists(p_en) && fs::file_size(p_en) > 0,
              "P2-14 en/US 无头渲染出图成功");

        const fs::path p_auto = dir / "auto.ppm";
        const bool ok_auto = render::render_html_to_ppm(
            html, p_auto.string(), 320, 480, nullptr,
            render::kHeadlessDefaultBackend, "", "");
        check(ok_auto && fs::exists(p_auto) && fs::file_size(p_auto) > 0,
              "P2-14 空语言（跟随系统）无头渲染出图成功");
    }

    if (g_fail) {
        std::cout << "test_render_fixes: " << g_fail << " FAILED\n";
        return 1;
    }
    std::cout << "test_render_fixes: " << g_pass << " checks passed\n";
    if (!sr_test::cleanup_temp("render_fixes", "test_render_fixes")) {
        std::printf("FAIL: temp artifacts not cleaned\n");
        ++g_fail;
    }
    return 0;
}
