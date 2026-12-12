// ============================================================
// test_render_fixes.cpp —— 渲染/平台核心 P2 修复批回归（render 域）
// 覆盖：
//   P2-1  SkiaRenderTarget 像素转换结果缓存（重复 rgba 不重复全缓冲遍历）
//   P2-3  文本宽度缓存稳定键（SkTypeface uniqueID，地址复用无污染）
//   P2-13 lookup_font 共享所有权返回（锁外/并发安全，unregister 后保活）
//   P2-14 HeadlessRenderer 语言/地区参数化 + 空语言跟随系统
// 平台定时器并发专项见 test_platform_timer.cpp（P2-11）。
// ============================================================
#include "../Render/HeadlessRenderer.h"
#include "../Render/SkiaBackend.h"
#include "../Render/SkiaMetrics.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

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
        auto rt = render::create_skia_target(64, 64);
        check(rt != nullptr, "P2-1 create_skia_target(64,64)");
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
    // P2-3：宽度缓存稳定键
    // ------------------------------------------------------------
    {
        using render::skia_detail::make_width_cache_key;
        const std::string k1 = make_width_cache_key(1, 16.0f, false, false, "abc");
        const std::string k1b = make_width_cache_key(1, 16.0f, false, false, "abc");
        const std::string k2 = make_width_cache_key(2, 16.0f, false, false, "abc");
        check(k1 == k1b, "P2-3 同输入键稳定");
        check(k1 != k2, "P2-3 不同 SkTypeface uniqueID 键不同（地址复用污染已消除）");
        check(make_width_cache_key(1, 16.0f, false, false, "ab") != k1, "P2-3 文本不同键不同");
        check(make_width_cache_key(1, 17.0f, false, false, "abc") != k1, "P2-3 字号不同键不同");
        check(make_width_cache_key(1, 16.0f, true, false, "abc") != k1, "P2-3 faux_bold 纳入键");
        check(make_width_cache_key(1, 16.0f, false, true, "abc") != k1, "P2-3 faux_italic 纳入键");
        check(k1.find("0x") == std::string::npos, "P2-3 键不含裸指针十六进制地址");
        check(k1.rfind("1|", 0) == 0, "P2-3 键以 uniqueID 十进制前缀开头");

        // 集成：真实 metrics 走 text_width 稳定键路径
        auto metrics = render::create_skia_metrics();
        check(metrics != nullptr, "P2-3 create_skia_metrics");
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
        using render::skia_detail::SkiaFontRec;
        using render::skia_detail::register_font;
        using render::skia_detail::lookup_font;
        using render::skia_detail::unregister_font;

        SkiaFontRec stable;
        stable.size = 12.5f;
        const litehtml::uint_ptr stable_h = register_font(stable);
        check(stable_h != 0, "P2-13 register_font");

        auto held = lookup_font(stable_h);
        check(held && held->size == 12.5f, "P2-13 lookup 返回非空 shared_ptr");

        // 解锁/摘除后，调用方持有的 shared_ptr 仍保活记录（旧裸指针语义会悬垂）
        unregister_font(stable_h);
        check(static_cast<bool>(held) && held->size == 12.5f,
              "P2-13 unregister 后已持有 shared_ptr 仍可安全读取");
        held.reset();
        check(!lookup_font(stable_h), "P2-13 unregister 后新 lookup 返回空");

        // 并发 register/lookup/unregister + 稳定句柄并发读
        SkiaFontRec stable2;
        stable2.size = 7.25f;
        const litehtml::uint_ptr stable_h2 = register_font(stable2);
        std::atomic<int> errors{0};
        const int kThreads = 8;
        const int kIters = 200;
        std::vector<std::thread> ths;
        for (int t = 0; t < kThreads; ++t) {
            ths.emplace_back([&] {
                for (int i = 0; i < kIters; ++i) {
                    SkiaFontRec r;
                    r.size = 10.0f + static_cast<float>(i % 7);
                    const litehtml::uint_ptr hh = register_font(std::move(r));
                    auto p = lookup_font(hh);
                    if (!p || p->size < 9.9f) { errors.fetch_add(1); }
                    unregister_font(hh);

                    auto q = lookup_font(stable_h2);
                    if (!q || q->size != 7.25f) { errors.fetch_add(1); }
                }
            });
        }
        for (auto& th : ths) th.join();
        check(errors.load() == 0, "P2-13 并发 register/lookup/unregister 无错误（shared_ptr 保活）");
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

        const fs::path dir = fs::temp_directory_path() / "sr_render_fixes";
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
    return 0;
}
