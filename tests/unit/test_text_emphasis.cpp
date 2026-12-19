// test_text_emphasis.cpp —— text-emphasis: dot 的绘制回归（横排 under/over）
//
// 背景：litehtml 一直完整解析 `text-emphasis*`（含继承），但**没有任何绘制路径读它**，
// 于是中文着重号 100% 丢失且不报错。本用例锁住新加的三件事：
//   1) dot + under：确实画出了点（与无着重的对照图相比墨量增加）；
//   2) 点在文字**下方**而不是压在字形上（下半带墨量增加、上半带不变）；
//   3) 不支持的形态（circle）：显式降级为不画 —— 与对照组逐像素相同。
//
// 判据用「暗像素计数」，不用固定坐标：字体度量变化时仍然成立（只要求点带来额外墨量）。

#include "../Render/HeadlessRenderer.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

int g_fail = 0;
int g_pass = 0;

void check(bool ok, const std::string& what) {
    if (ok) { std::printf("[PASS] %s\n", what.c_str()); ++g_pass; }
    else    { std::printf("[FAIL] %s\n", what.c_str()); ++g_fail; }
}

bool load_ppm(const fs::path& p, int& w, int& h, std::vector<std::uint8_t>& rgb) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    std::string magic;
    f >> magic;
    if (magic != "P6") return false;
    int maxv = 0;
    f >> w >> h >> maxv;
    if (w <= 0 || h <= 0 || maxv != 255) return false;
    f.get();
    rgb.resize(static_cast<std::size_t>(w) * h * 3);
    f.read(reinterpret_cast<char*>(rgb.data()), static_cast<std::streamsize>(rgb.size()));
    return static_cast<std::size_t>(f.gcount()) == rgb.size();
}

// 统计 [y0,y1) 带内的暗像素数（点与字形都算墨）
long dark_in_band(const std::vector<std::uint8_t>& rgb, int w, int h, int y0, int y1) {
    long n = 0;
    if (y1 > h) y1 = h;
    for (int y = y0; y < y1 && y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const std::size_t i = (static_cast<std::size_t>(y) * w + x) * 3;
            const int lum = (rgb[i] + rgb[i + 1] + rgb[i + 2]) / 3;
            if (lum < 140) ++n;
        }
    }
    return n;
}

std::string page(const std::string& body_css) {
    return "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>"
           "html,body{margin:0;padding:0;background:#ffffff;color:#000000;}"
           "p{margin:8px;font-family:sans-serif;font-size:32px;line-height:64px;"
           "white-space:nowrap;}"
           + body_css +
           "</style></head><body><p>中文字示例</p></body></html>";
}

bool render_case(const fs::path& out, const std::string& html) {
    return render::render_html_to_ppm(html, out.string(), 320, 120);
}

} // namespace

int main() {
    const fs::path out_dir = fs::current_path() / "test-output" / "text-emphasis";
    std::error_code ec;
    fs::create_directories(out_dir, ec);

    const fs::path plain_p = out_dir / "plain.ppm";
    const fs::path dot_p = out_dir / "dot.ppm";
    const fs::path circle_p = out_dir / "circle.ppm";

    if (!render_case(plain_p, page("")) ||
        !render_case(dot_p, page("p{text-emphasis:dot;text-emphasis-position:under;}")) ||
        !render_case(circle_p, page("p{text-emphasis:circle;text-emphasis-position:under;}"))) {
        std::printf("[FAIL] 渲染入口不可用（render_html_to_ppm 返回 false）\n");
        return 1;
    }

    int wp = 0, hp = 0, wd = 0, hd = 0, wc = 0, hc = 0;
    std::vector<std::uint8_t> plain, dot, circle;
    if (!load_ppm(plain_p, wp, hp, plain) || !load_ppm(dot_p, wd, hd, dot) ||
        !load_ppm(circle_p, wc, hc, circle)) {
        std::printf("[FAIL] PPM 解析失败\n");
        return 1;
    }
    check(wp == wd && hp == hd && wd == wc && hd == hc, "三种情况画布尺寸一致");

    const int mid = hd / 2;
    const long plain_all = dark_in_band(plain, wp, hp, 0, hp);
    const long dot_all = dark_in_band(dot, wd, hd, 0, hd);
    const long plain_low = dark_in_band(plain, wp, hp, mid, hp);
    const long dot_low = dark_in_band(dot, wd, hd, mid, hd);
    const long plain_high = dark_in_band(plain, wp, hp, 0, mid);
    const long dot_high = dark_in_band(dot, wd, hd, 0, mid);

    std::printf("[INFO] 墨量 plain=%ld dot=%ld（下半 %ld→%ld，上半 %ld→%ld）\n",
                plain_all, dot_all, plain_low, dot_low, plain_high, dot_high);

    check(dot_all > plain_all, "dot 增加了墨量（点被画出来）");
    check(dot_low > plain_low, "点落在文字下方（下半带墨量增加）");
    // 上半带只应受 AA 影响：允许小幅波动，但不能出现「点画到上面」的明显增量
    check(dot_high <= plain_high + (plain_high / 10 + 2), "点没有画到文字上方");

    const long circle_all = dark_in_band(circle, wc, hc, 0, hc);
    check(circle_all == plain_all, "不支持的形态（circle）降级为不绘制（与对照逐像素同墨量）");

    std::printf("\ntest_text_emphasis: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
