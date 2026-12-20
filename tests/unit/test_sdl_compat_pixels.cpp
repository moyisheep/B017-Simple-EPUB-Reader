// ============================================================
// test_sdl_compat_pixels.cpp —— SDL 兼容层落屏像素转换回归
//
// 覆盖 sr_convert_rgb24/rgba32 的核心展开（SdlCompatWindow.cpp）：
//   * RGB24 → XRGB/BGRX，宽度 1..40 全覆盖（含 SIMD 4 像素批 + 尾像素路径）
//   * RGBA32 → XRGB（alpha 丢弃/X 填充）与 BGRA（通道交换、alpha 保留）
//   * 源/目标 stride 不等（行尾留空不得被写坏）
// 参考实现逐像素独立计算，与向量化实现互不依赖。
//
// 背景：SIMD 分支一次装载 16 字节只消耗 12 字节源数据，旧实现只在「4 像素装得下」
// 时进入批处理，最后一组会读到行尾之外（末行即缓冲之外，属堆越界读）；本测试锁定
// 尾像素与行界的字节级结果，防止该路径被改回越界写法后再出现像素错位。
// ============================================================
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

// 被测算子一律用生产头里的声明，不在测试里手写 extern：
//   plat::rgb24_to_x32 / plat::rgba32_to_x32 —— SdlCompatInternal.h（SdlCompatWindow.cpp）
//   plat::utf8_to_wide / plat::wide_to_utf8   —— sr_base.h（经 SdlCompatInternal.h 的 wx/compat.h 带入）
// 手写声明会在签名漂移时静默通过编译、链接期才炸或在运行期读错参数。
#include "SdlCompatInternal.h"

#include "SdlBackend.h"   // SR_BENCH：帧链路微基准（隔离层/帧首清零）

// sdl_compat 静态库整对象链接会把 SdlCompatCore.cpp 的 wxEntry 带进来，它引用
// 应用侧提供的 wxCreateApp；本测试从不进入 wxEntry，给一个占位实现满足链接即可。
wxApp* wxCreateApp() { return nullptr; }

namespace {

int g_fail = 0;
int g_pass = 0;

void check(bool ok, const char* what)
{
    if (ok) { ++g_pass; }
    else { std::printf("[FAIL] %s\n", what); ++g_fail; }
}

// 参考实现：RGB24 → 32 位，逐字节，不共享向量化分支的任何假设。
void ref_rgb24_to_x32(const unsigned char* src, int w, int h, int srcStride,
                      unsigned char* dst, int dstStride, bool bgra)
{
    for (int y = 0; y < h; ++y) {
        const unsigned char* s = src + static_cast<std::size_t>(y) * srcStride;
        unsigned char* d = dst + static_cast<std::size_t>(y) * dstStride;
        for (int x = 0; x < w; ++x) {
            const unsigned char r = s[x * 3 + 0], g = s[x * 3 + 1], b = s[x * 3 + 2];
            d[x * 4 + 0] = bgra ? b : r;
            d[x * 4 + 1] = g;
            d[x * 4 + 2] = bgra ? r : b;
            d[x * 4 + 3] = 0xFF;
        }
    }
}

void ref_rgba32_to_x32(const unsigned char* src, int w, int h, int srcStride,
                       unsigned char* dst, int dstStride, bool bgra, bool keepAlpha)
{
    for (int y = 0; y < h; ++y) {
        const unsigned char* s = src + static_cast<std::size_t>(y) * srcStride;
        unsigned char* d = dst + static_cast<std::size_t>(y) * dstStride;
        for (int x = 0; x < w; ++x) {
            d[x * 4 + 0] = bgra ? s[x * 4 + 2] : s[x * 4 + 0];
            d[x * 4 + 1] = s[x * 4 + 1];
            d[x * 4 + 2] = bgra ? s[x * 4 + 0] : s[x * 4 + 2];
            d[x * 4 + 3] = keepAlpha ? s[x * 4 + 3] : 0xFF;
        }
    }
}

std::vector<unsigned char> make_src(int w, int h, int bpp, int srcStride, unsigned seed)
{
    std::vector<unsigned char> v(static_cast<std::size_t>(srcStride) * h, 0);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w * bpp; ++x) {
            v[static_cast<std::size_t>(y) * srcStride + x] =
                static_cast<unsigned char>((seed + 37 * y + 11 * x) & 0xFF);
        }
    }
    return v;
}

// 目标缓冲用哨兵填充：任何越界写都会改变哨兵，从而被断言发现。
constexpr unsigned char kSentinel = 0xA5;

bool compare_rows(const unsigned char* got, const unsigned char* want,
                  int w, int h, int dstStride, int bpp)
{
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w * bpp; ++x) {
            if (got[static_cast<std::size_t>(y) * dstStride + x] !=
                want[static_cast<std::size_t>(y) * dstStride + x]) return false;
        }
    }
    return true;
}

bool sentinels_intact(const unsigned char* buf, int total, int w, int h, int dstStride, int bpp)
{
    for (int y = 0; y < h; ++y) {
        for (int x = w * bpp; x < dstStride; ++x)
            if (buf[static_cast<std::size_t>(y) * dstStride + x] != kSentinel) return false;
    }
    for (int i = dstStride * h; i < total; ++i)
        if (buf[i] != kSentinel) return false;
    return true;
}

} // namespace

int main()
{
    const int h = 3;
    // 宽度 1..40：覆盖 SIMD 批（4 像素）与各长度尾像素（1/2/3/4/5 像素余量）。
    for (int w = 1; w <= 40; ++w) {
        for (int order = 0; order < 2; ++order) {
            const bool bgra = order != 0;
            const int srcStride = w * 3 + 5;
            const int dstStride = w * 4 + 7;
            const std::vector<unsigned char> src = make_src(w, h, 3, srcStride, 17u + w);
            std::vector<unsigned char> got(static_cast<std::size_t>(dstStride) * h, kSentinel);
            std::vector<unsigned char> want(static_cast<std::size_t>(dstStride) * h, kSentinel);
            plat::rgb24_to_x32(src.data(), w, h, srcStride, got.data(), dstStride, bgra);
            ref_rgb24_to_x32(src.data(), w, h, srcStride, want.data(), dstStride, bgra);
            char label[96];
            std::snprintf(label, sizeof(label), "rgb24→x32 w=%d %s 像素一致",
                          w, bgra ? "BGRX" : "RGBX");
            check(compare_rows(got.data(), want.data(), w, h, dstStride, 4), label);
            std::snprintf(label, sizeof(label), "rgb24→x32 w=%d %s 不越界写目标",
                          w, bgra ? "BGRX" : "RGBX");
            check(sentinels_intact(got.data(), static_cast<int>(got.size()), w, h, dstStride, 4),
                  label);
        }

        for (int variant = 0; variant < 4; ++variant) {
            const bool bgra = (variant & 1) != 0;
            const bool keepAlpha = (variant & 2) != 0;
            const int srcStride = w * 4 + 3;
            const int dstStride = w * 4 + 9;
            const std::vector<unsigned char> src = make_src(w, h, 4, srcStride, 91u + w);
            std::vector<unsigned char> got(static_cast<std::size_t>(dstStride) * h, kSentinel);
            std::vector<unsigned char> want(static_cast<std::size_t>(dstStride) * h, kSentinel);
            plat::rgba32_to_x32(src.data(), w, h, srcStride, got.data(), dstStride, bgra, keepAlpha);
            ref_rgba32_to_x32(src.data(), w, h, srcStride, want.data(), dstStride, bgra, keepAlpha);
            char label[128];
            std::snprintf(label, sizeof(label), "rgba32→x32 w=%d %s%s 像素一致", w,
                          bgra ? "BGRA" : "RGBA", keepAlpha ? "/keepA" : "/fillA");
            check(compare_rows(got.data(), want.data(), w, h, dstStride, 4), label);
            std::snprintf(label, sizeof(label), "rgba32→x32 w=%d %s%s 不越界写目标", w,
                          bgra ? "BGRA" : "RGBA", keepAlpha ? "/keepA" : "/fillA");
            check(sentinels_intact(got.data(), static_cast<int>(got.size()), w, h, dstStride, 4),
                  label);
        }
    }

    // 单行、无行尾间隙（dstStride == w*4，末行即缓冲末尾）：最容易被 SIMD 越界读的形态。
    for (int w = 1; w <= 20; ++w) {
        const int srcStride = w * 3;
        const std::vector<unsigned char> src = make_src(w, 1, 3, srcStride, 7u + w);
        std::vector<unsigned char> got(static_cast<std::size_t>(w) * 4, kSentinel);
        std::vector<unsigned char> want(static_cast<std::size_t>(w) * 4, kSentinel);
        plat::rgb24_to_x32(src.data(), w, 1, srcStride, got.data(), w * 4, false);
        ref_rgb24_to_x32(src.data(), w, 1, srcStride, want.data(), w * 4, false);
        char label[96];
        std::snprintf(label, sizeof(label), "紧凑缓冲 rgb24 w=%d 像素一致", w);
        check(got == want, label);
    }

    // UTF-8 ↔ wchar_t 往返必须与 wchar_t 宽度无关（Win 16 位用代理对、Linux 32 位
    // 直接存码点）。旧实现无条件写代理对，在 32 位 wchar_t 平台会把一个补充平面
    // 字符拆成两个字符（emoji/CJK 扩展 B 文本被切碎）。
    {
        const char* samples[] = {
            "ASCII only",
            "中文测试",
            "\xE4\xB8\xAD\xF0\x9F\x98\x80",   // 中 + 😀(U+1F600, 4 字节 UTF-8)
            "\xF0\x9F\x98\x80\xF0\x9F\x98\x81", // 两个 4 字节字符
            "\xE2\x82\xAC 5",                 // €
        };
        for (const char* s : samples) {
            const std::wstring w = plat::utf8_to_wide(s, std::char_traits<char>::length(s));
            const std::string back = plat::wide_to_utf8(w.data(), w.size());
            char label[128];
            std::snprintf(label, sizeof(label), "UTF-8 往返一致: %.40s", s);
            check(back == s, label);
        }
        // 单个补充平面字符：Windows 16 位 wchar_t 占 2（代理对），其他平台占 1。
        const std::wstring emoji = plat::utf8_to_wide("\xF0\x9F\x98\x80", 4);
        check(emoji.size() == (sizeof(wchar_t) == 2 ? 2u : 1u),
              "UTF-8 4 字节字符按 wchar_t 宽度译码");
    }

    // SR_BENCH=1：帧链路微基准（不做断言，仅打印；量化 perf 改动收益）。
    if (std::getenv("SR_BENCH")) {
        using clk = std::chrono::steady_clock;
        auto ms = [](clk::time_point a, clk::time_point b) {
            return std::chrono::duration<double, std::milli>(b - a).count();
        };
        const int W = 1920, H = 1080;
        const int kIters = 20;
        auto rt = render::create_sdl_target(W, H);
        double t_clear = 0.0, t_noclear = 0.0;
        for (int i = 0; i < kIters; ++i) {
            auto t0 = clk::now(); rt->begin(W, H, true); t_clear += ms(t0, clk::now());
        }
        for (int i = 0; i < kIters; ++i) {
            auto t0 = clk::now(); rt->begin(W, H, false); t_noclear += ms(t0, clk::now());
        }
        std::vector<unsigned char> rgb(static_cast<std::size_t>(W) * H * 3, 0x40);
        std::vector<unsigned char> x32(static_cast<std::size_t>(W) * H * 4, 0);
        double t_conv = 0.0;
        for (int i = 0; i < kIters; ++i) {
            auto t0 = clk::now();
            plat::rgb24_to_x32(rgb.data(), W, H, W * 3, x32.data(), W * 4, true);
            t_conv += ms(t0, clk::now());
        }
        litehtml::border_radiuses rr{};
        const litehtml::web_color red{255, 0, 0, 255};
        const litehtml::web_color white{255, 255, 255, 255};
        double t_op_full = 0.0, t_op_card = 0.0;
        for (int i = 0; i < kIters; ++i) {
            rt->begin(W, H, false);
            rt->clear_background(white);
            auto t0 = clk::now();
            rt->push_opacity(0.5f);
            rt->fill_rect(0, 0, W, H, red);
            rt->pop_opacity();
            t_op_full += ms(t0, clk::now());
        }
        for (int i = 0; i < kIters; ++i) {
            rt->begin(W, H, false);
            rt->clear_background(white);
            rt->push_clip(litehtml::position{40, 40, 400, 300}, rr);
            auto t0 = clk::now();
            rt->push_opacity(0.5f);
            rt->fill_rect(40, 40, 400, 300, red);
            rt->pop_opacity();
            t_op_card += ms(t0, clk::now());
            rt->pop_clip();
        }
        std::printf("[bench] 1920x1080: begin(clear=true)=%.3fms begin(clear=false)=%.3fms "
                    "rgb24->x32=%.3fms opacity_group(full)=%.3fms opacity_group(400x300)=%.3fms\n",
                    t_clear / kIters, t_noclear / kIters, t_conv / kIters,
                    t_op_full / kIters, t_op_card / kIters);

        // 文本 shaping 吞吐：每行文本唯一（绕开宽度缓存），统计「测量一行」的平均耗时。
        {
            auto metrics = render::create_sdl_metrics();
            litehtml::font_description d;
            d.size = 16.0f;
            d.weight = 400;
            d.style = litehtml::font_style_normal;
            d.family = "serif";
            litehtml::font_metrics fm{};
            const litehtml::uint_ptr h = metrics->create_font(d, &fm);
            const int kLines = 2000;
            double t_meas = 0.0;
            long sink = 0;
            for (int i = 0; i < kLines; ++i) {
                // 每行 60 个 CJK+ASCII 混排字符，末尾带唯一序号 → 缓存不命中
                std::string line = "中文排版测量基线测试行，hello world 0123456789 #";
                line += std::to_string(i);
                line += std::string(30, 'x');
                auto t0 = clk::now();
                sink += static_cast<long>(static_cast<float>(metrics->text_width(line.c_str(), h)) * 64.0f);
                t_meas += ms(t0, clk::now());
            }
            std::printf("[bench] text_width 单行 = %.1f us/行（%d 次合计 %.1f ms, sink=%ld）\n",
                        t_meas * 1000.0 / kLines, kLines, t_meas, sink);
            // 多线程测量：全局 FT 锁（g_ft_mtx）会把预排版 worker 与 UI 线程串行化，
            // 这里量化「每线程 1000 行」在 1/2/4 线程下的墙钟，作为 per-thread face
            // 改造前后的直接对比口径。
            for (int threads = 1; threads <= 4; threads *= 2) {
                auto t0 = clk::now();
                std::vector<std::thread> pool;
                std::atomic<long> sink2{0};
                for (int t = 0; t < threads; ++t) {
                    pool.emplace_back([&, t] {
                        long local = 0;
                        for (int i = 0; i < 1000; ++i) {
                            std::string line = "并发测量基线中文混排 hello 0123456789 #";
                            line += std::to_string(t);
                            line += '_';
                            line += std::to_string(i);
                            local += static_cast<long>(
                                static_cast<float>(metrics->text_width(line.c_str(), h)) * 64.0f);
                        }
                        sink2.fetch_add(local);
                    });
                }
                for (auto& th : pool) th.join();
                const double wall = ms(t0, clk::now());
                std::printf("[bench] text_width 并发 threads=%d 行/线程=1000 墙钟=%.0fms "
                            "吞吐=%.0f 行/秒 (sink=%ld)\n",
                            threads, wall, threads * 1000.0 * 1000.0 / wall, sink2.load());
            }
            metrics->delete_font(h);
        }
    }

    // ---- AVX2 / 宽幅：三条实现（标量参考、SSE 分派、AVX2 直呼）逐字节对拍 ----
    // AVX2 每 8 像素做两次重叠的 16 字节装载（s、s+12），最深触到行内第 28 字节，
    // 所以行尾余量门槛是 10 像素；特意选 10/11/12/19/20/67/1007/1008 压这个边界。
    {
        const bool avx2 = plat::rgb24_x32_avx2_active();
        std::printf("[rgb] cpu_avx2=%d avx2_active=%d\n",
                    plat::cpu_supports_avx2() ? 1 : 0, avx2 ? 1 : 0);
        const int wide[] = {10, 11, 12, 19, 20, 67, 1007, 1008};
        for (int w : wide) {
            for (int order = 0; order < 2; ++order) {
                const bool bgra = order != 0;
                const int srcStride = w * 3 + 7;
                const int dstStride = w * 4 + 5;
                const std::size_t bytes = static_cast<std::size_t>(dstStride) * 2;
                const std::vector<unsigned char> src = make_src(w, 2, 3, srcStride, 7u + w);
                std::vector<unsigned char> want(bytes, kSentinel);
                std::vector<unsigned char> sse(bytes, kSentinel);
                std::vector<unsigned char> avx(bytes, kSentinel);
                plat::rgb24_to_x32_scalar(src.data(), w, 2, srcStride, want.data(), dstStride, bgra);
                plat::rgb24_to_x32_simd(src.data(), w, 2, srcStride, sse.data(), dstStride, bgra);
                char label[128];
                std::snprintf(label, sizeof(label), "rgb24→x32 w=%d %s scalar==simd",
                              w, bgra ? "BGRX" : "RGBX");
                check(compare_rows(sse.data(), want.data(), w, 2, dstStride, 4), label);
                if (avx2) {
                    plat::rgb24_to_x32_avx2(src.data(), w, 2, srcStride, avx.data(),
                                            dstStride, bgra);
                    std::snprintf(label, sizeof(label), "rgb24→x32 w=%d %s avx2==scalar",
                                  w, bgra ? "BGRX" : "RGBX");
                    check(compare_rows(avx.data(), want.data(), w, 2, dstStride, 4), label);
                }
            }
        }
    }

    // ---- wxIconBundle 不再静默丢弃图标对象 ----
    // 旧实现里 AddIcon(const wxIcon&) 是空体：UiKit::ApplyAppIcon 的 wxIcon 兜底
    // 分支加进去等于没加（GetIconCount 不增、GetIcon 取不回）。这里锁住「登记即可
    // 取回」这条语义，避免以后又退回静默桩。
    {
        wxIconBundle bundle;
        check(bundle.GetIconCount() == 0, "iconbundle: 空 bundle 图标数 0");
        bundle.AddIcon(wxString("a.ico"), 0);
        check(bundle.GetIconCount() == 1, "iconbundle: AddIcon(路径) 计入");
        wxIcon icon(wxString("b.ico"), 0);
        check(icon.IsOk(), "iconbundle: wxIcon(路径).IsOk() 如实为真");
        bundle.AddIcon(icon);
        check(bundle.GetIconCount() == 2, "iconbundle: AddIcon(wxIcon) 不再丢弃");
        check(bundle.GetIcon(1).IsOk(), "iconbundle: GetIcon(1) 可取回对象图标");
        check(bundle.GetIcon(1).GetPath() == wxString("b.ico"),
              "iconbundle: 取回的图标保留原路径");
        wxIcon bad(wxString(), 0);
        check(!bad.IsOk(), "iconbundle: 空路径 IsOk() 为假（反向用例）");
        bundle.AddIcon(bad);
        check(bundle.GetIconCount() == 2, "iconbundle: 无效图标不入册（反向用例）");
    }

    if (g_fail) {
        std::printf("test_sdl_compat_pixels: %d FAILED\n", g_fail);
        return 1;
    }
    std::printf("test_sdl_compat_pixels: %d checks passed\n", g_pass);
    return 0;
}
