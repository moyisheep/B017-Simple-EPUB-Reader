// test_text_emphasis.cpp —— text-emphasis 着重号绘制的回归（横排 under/over）
//
// 现状核对（重要，别再搞错）：着重号**不是**由 litehtml 画的，也不是「解析了没人画」——
// litehtml 只把 `text-emphasis-style/position/color` 塞进 font_description
// （css_properties.cpp:706），真正的绘制在渲染后端 `SdlBackend::draw_text` 里
// （阶段16 实现：dot/circle/double-circle/triangle/sesame，open 走描边，under/over
// 贴行盒上下缘，颜色缺省随文字色并走夜间 remap）。本用例是这套绘制的第一份回归护栏。
//
// 判据用「暗像素带统计」而不是固定坐标：字体度量或半径微调时仍然成立，只要求
// 「点必须出现在正确的半区，且另一侧不被污染」。
//
// 覆盖：
//   1) dot + under：下半带墨量增加、上半带不变；
//   2) circle + under：同样落在下半带（半径更大，增量应不小于 dot）；
//   3) dot + over：上半带墨量增加、下半带不变（位置语义反向）；
//   4) 无声明（对照）：两侧都不额外增墨。

#include "../Platform/OutputDir.h"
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

long dark_in_band(const std::vector<std::uint8_t>& rgb, int w, int h, int y0, int y1) {
    long n = 0;
    if (y0 < 0) y0 = 0;
    if (y1 > h) y1 = h;
    for (int y = y0; y < y1; ++y) {
        for (int x = 0; x < w; ++x) {
            const std::size_t i = (static_cast<std::size_t>(y) * w + x) * 3;
            if ((rgb[i] + rgb[i + 1] + rgb[i + 2]) / 3 < 140) ++n;
        }
    }
    return n;
}

std::string page(const std::string& extra_css) {
    return "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><style>"
           "html,body{margin:0;padding:0;background:#ffffff;color:#000000;}"
           "p{margin:8px;font-family:sans-serif;font-size:32px;line-height:64px;"
           "white-space:nowrap;}"
           + extra_css +
           "</style></head><body><p>中文字示例</p></body></html>";
}

bool render_case(const fs::path& out, const std::string& html) {
    return render::render_html_to_ppm(html, out.string(), 320, 120);
}

struct Band {
    long top = 0, bottom = 0;
};

Band measure(const std::vector<std::uint8_t>& rgb, int w, int h) {
    Band b;
    b.top = dark_in_band(rgb, w, h, 0, h / 2);
    b.bottom = dark_in_band(rgb, w, h, h / 2, h);
    return b;
}

} // namespace

int main() {
    const fs::path out_dir = plat::output_dir("text-emphasis");
    std::error_code ec;
    fs::create_directories(out_dir, ec);

    struct Case {
        const char* name;
        const char* css;
    };
    const Case cases[] = {
        {"plain", ""},
        {"dot_under", "p{text-emphasis:dot;text-emphasis-position:under;}"},
        {"circle_under", "p{text-emphasis:circle;text-emphasis-position:under;}"},
        {"dot_over", "p{text-emphasis:dot;text-emphasis-position:over;}"},
    };

    Band bands[4];
    for (int i = 0; i < 4; ++i) {
        const fs::path out = out_dir / (std::string(cases[i].name) + ".ppm");
        if (!render_case(out, page(cases[i].css))) {
            std::printf("[FAIL] 渲染入口不可用（%s）\n", cases[i].name);
            return 1;
        }
        int w = 0, h = 0;
        std::vector<std::uint8_t> rgb;
        if (!load_ppm(out, w, h, rgb)) {
            std::printf("[FAIL] PPM 解析失败（%s）\n", cases[i].name);
            return 1;
        }
        bands[i] = measure(rgb, w, h);
        std::printf("[INFO] %-12s top=%ld bottom=%ld\n", cases[i].name, bands[i].top, bands[i].bottom);
    }

    // 0=plain 1=dot_under 2=circle_under 3=dot_over
    check(bands[1].bottom > bands[0].bottom, "dot + under：下半带墨量增加（点画在文字下方）");
    check(bands[1].top <= bands[0].top + (bands[0].top / 10 + 2),
          "dot + under：上半带不被污染");

    check(bands[2].bottom > bands[0].bottom, "circle + under：下半带墨量增加（引擎支持 circle 形态）");
    check(bands[2].bottom >= bands[1].bottom,
          "circle 的墨量不小于 dot（半径更大：0.16em vs 0.10em）");
    check(bands[2].top <= bands[0].top + (bands[0].top / 10 + 2),
          "circle + under：上半带不被污染");

    check(bands[3].top > bands[0].top, "dot + over：上半带墨量增加（position 语义反向）");
    check(bands[3].bottom <= bands[0].bottom + (bands[0].bottom / 10 + 2),
          "dot + over：下半带不被污染");

    std::printf("\ntest_text_emphasis: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
