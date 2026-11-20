// test_headless_render.cpp —— 离屏渲染通道回归（render-split-plan 步骤 5）
//
// 覆盖：
//   1. 基础 HTML → PPM / PNG 出图（通道冒烟）
//   2. 像素断言：非全白/全黑、正文笔画存在、亮度合理（防"空页/糊页"回归）
//   3. TXTBook 章节文本 → 离屏渲染（书源 HTML 路径）
//   4. testdata/_t3.html（kobo 克隆黄金样本，14pt + 嵌套结构）→ PNG 验收
//   5. 三配色变体（Light/Sepia/Dark 调色板）渲染差异
//
// 产物保留在输出目录（默认 <cwd>/test-output，SR_TEST_OUT 可覆盖）供人工检查，
// 测试自身不做任何删除。testdata 路径由 argv[1] 或 SR_TESTDATA 指定（ctest 接线传入）。
#include "HeadlessRenderer.h"
#include "SoftwareBackend.h"

#include "TXTBook.h"
#include "TextUtil.h"

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

int g_fail = 0;
int g_pass = 0;

void check(bool ok, const std::string& what) {
    if (ok) { std::cout << "[PASS] " << what << "\n"; ++g_pass; }
    else    { std::cout << "[FAIL] " << what << "\n"; ++g_fail; }
}

fs::path out_dir() {
    if (const char* env = std::getenv("SR_TEST_OUT")) return fs::path(env);
    return fs::current_path() / "test-output";
}

fs::path testdata_dir(const std::vector<std::string>& args) {
    if (args.size() > 1) return fs::path(args[1]);
    if (const char* env = std::getenv("SR_TESTDATA")) return fs::path(env);
    return fs::current_path() / "testdata";
}

std::string slurp(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

// P6 PPM 解析（HeadlessRenderer 通道的落盘格式），返回 w/h 与 RGB 数据。
bool load_ppm(const fs::path& p, int& w, int& h, std::vector<std::uint8_t>& rgb) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    std::string magic;
    f >> magic;
    if (magic != "P6") return false;
    int maxv = 0;
    f >> w >> h >> maxv;
    if (w <= 0 || h <= 0 || maxv != 255) return false;
    f.get();   // 单个空白
    rgb.resize(static_cast<std::size_t>(w) * h * 3);
    f.read(reinterpret_cast<char*>(rgb.data()), static_cast<std::streamsize>(rgb.size()));
    return static_cast<std::size_t>(f.gcount()) == rgb.size();
}

struct Stats {
    double white_ratio = 0.0;   // 近白（>=240 均值）
    double dark_ratio = 0.0;    // 近黑（<=80 均值）——正文笔画
    double mean = 0.0;          // 平均亮度 0..255
    int first_ink_y = -1;       // 第一行含非背景像素的 y（内容起点）
};

Stats stats_of(const std::vector<std::uint8_t>& rgb, int w, int h) {
    Stats s;
    if (rgb.empty() || w <= 0 || h <= 0) return s;
    const std::size_t n = rgb.size() / 3;
    double sum = 0.0;
    std::size_t white = 0, dark = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const double v = (rgb[i * 3 + 0] + rgb[i * 3 + 1] + rgb[i * 3 + 2]) / 3.0;
        sum += v;
        if (v >= 240.0) ++white;
        if (v <= 80.0) ++dark;
    }
    s.white_ratio = static_cast<double>(white) / static_cast<double>(n);
    s.dark_ratio = static_cast<double>(dark) / static_cast<double>(n);
    s.mean = sum / static_cast<double>(n);
    // 内容起点：逐行扫描，第一行出现 >=4 个非近白像素即认为有笔画
    for (int y = 0; y < h && s.first_ink_y < 0; ++y) {
        int ink = 0;
        for (int x = 0; x < w; ++x) {
            const std::size_t i = (static_cast<std::size_t>(y) * w + x) * 3;
            const double v = (rgb[i] + rgb[i + 1] + rgb[i + 2]) / 3.0;
            if (v < 200.0 && ++ink >= 4) { s.first_ink_y = y; break; }
        }
    }
    return s;
}

void check_page_pixels(const Stats& s, const std::string& what) {
    check(s.white_ratio < 0.995, what + ": not all-white (content present)");
    check(s.white_ratio > 0.30, what + ": mostly background (not all-black)");
    check(s.dark_ratio > 0.0002, what + ": text strokes present");
    check(s.mean > 100.0 && s.mean < 255.0, what + ": mean brightness sane");
    check(s.first_ink_y >= 0 && s.first_ink_y < 200,
          what + ": content starts near top");
}

} // namespace

int main(int argc, char** argv) {
    const std::vector<std::string> args(argv, argv + argc);
    const fs::path out = out_dir();
    std::error_code ec;
    fs::create_directories(out, ec);
    std::cout << "test-output: " << out.string() << "\n";

    // ---- 1. 基础 HTML → PPM / PNG（通道冒烟 + 像素断言） ----
    const std::string basic =
        "<html><body style='background:#ffffff;color:#202020;padding:12px;'>"
        "<h1>SimpleReader</h1><p>Cross-platform headless test.</p>"
        "<p>Second paragraph for line wrapping verification.</p></body></html>";
    const std::string ppm_path = (out / "01_basic.ppm").string();
    const std::string png_path = (out / "01_basic.png").string();

    check(render::render_html_to_ppm(basic, ppm_path, 400, 300), "basic PPM render");
    {
        int w = 0, h = 0;
        std::vector<std::uint8_t> rgb;
        check(load_ppm(ppm_path, w, h, rgb), "basic PPM parseable (P6)");
        check(w == 400, "basic PPM width 400");
        check_page_pixels(stats_of(rgb, w, h), "basic PPM");
    }
    check(render::render_html_to_png(basic, png_path, 400, 300), "basic PNG render");
    {
        std::ifstream f(png_path, std::ios::binary);
        char sig[8] = {};
        f.read(sig, 8);
        check(f.gcount() == 8 && static_cast<unsigned char>(sig[0]) == 0x89 &&
              sig[1] == 'P' && sig[2] == 'N' && sig[3] == 'G',
              "basic PNG signature");
        check(fs::file_size(png_path) > 100, "basic PNG non-trivial size");
    }

    // ---- 2. TXTBook 章节文本 → 离屏渲染（书源 HTML 路径） ----
    const fs::path txt_path = out / "fixture_book.txt";
    {
        std::ofstream f(txt_path, std::ios::binary);
        f << "第1章 测试\n\n跨平台核心验证。Headless render pipeline check.\n";
        f << "\n第2章 续\n\n更多正文内容用于渲染换行。\n";
    }
    bool book_ok = false;
    {
        TextBook tb;
        book_ok = tb.load(bookutil::utf8_path_to_wide(txt_path.string()));
        check(book_ok, "TXTBook load");
        if (book_ok) {
            check(!tb.get_spine().empty(), "TXTBook spine non-empty");
            const std::string ch = tb.get_string(tb.get_spine()[0].href);
            check(ch.find("Headless render pipeline check.") != std::string::npos,
                  "TXTBook chapter text readable");
            if (!ch.empty()) {
                check(render::render_html_to_ppm(ch, (out / "02_txt_ch1.ppm").string(), 720, 480),
                      "TXTBook chapter PPM render");
            }
        }
    }

    // ---- 3. 黄金样本 testdata/_t3.html（kobo 克隆，14pt + 嵌套结构）→ PNG 验收 ----
    const fs::path t3 = testdata_dir(args) / "_t3.html";
    if (fs::exists(t3)) {
        const std::string t3_html = slurp(t3);
        const std::string t3_png = (out / "03_t3_kobo.png").string();
        const std::string t3_ppm = (out / "03_t3_kobo.ppm").string();
        check(render::render_html_to_png(t3_html, t3_png, 800, 1200), "_t3.html PNG render");
        check(render::render_html_to_ppm(t3_html, t3_ppm, 800, 1200), "_t3.html PPM render");
        int w = 0, h = 0;
        std::vector<std::uint8_t> rgb;
        if (load_ppm(t3_ppm, w, h, rgb)) {
            check(w == 800 && h > 0 && h <= 1200, "_t3.html page dims within cap");
            const Stats s = stats_of(rgb, w, h);
            check_page_pixels(s, "_t3.html");
            std::cout << "  [info] _t3 stats: white=" << s.white_ratio
                      << " dark=" << s.dark_ratio << " mean=" << s.mean
                      << " first_ink_y=" << s.first_ink_y << "\n";
            // 14pt 正文（≈18.7px）的行应产生可观的笔画覆盖；标题区（前 120px）
            // 必须有内容（"List of Illustrations" 居中标题）
            check(s.first_ink_y <= 120, "_t3.html heading near top");
        } else {
            check(false, "_t3.html PPM parseable");
        }
    } else {
        std::cout << "[SKIP] testdata/_t3.html not found at " << t3.string() << "\n";
    }

    // ---- 4. 三配色变体（调色板差异；ppm 供像素统计，png 留档） ----
    auto hex_rgb = [](unsigned c) {
        char buf[16];
        std::snprintf(buf, sizeof(buf), "#%02x%02x%02x",
                      (c) & 0xFF, (c >> 8) & 0xFF, (c >> 16) & 0xFF);
        return std::string(buf);
    };
    auto variant_html = [&](unsigned bg, unsigned fg, const char* label) {
        return std::string("<!DOCTYPE html><html><head><style>"
            "body{margin:16px;background:" + hex_rgb(bg) + ";color:" + hex_rgb(fg) +
            ";font-size:16px;} h1{font-size:22px;}</style></head><body>"
            "<h1>Palette: ") + label + "</h1><p>Reading ergonomics check.</p></body></html>";
    };
    auto variant_ppm = [&](unsigned bg, unsigned fg, const char* label, const char* fname) {
        const std::string p = (out / fname).string();
        if (!render::render_html_to_ppm(variant_html(bg, fg, label), p, 640, 360)) return false;
        int w = 0, h = 0;
        std::vector<std::uint8_t> rgb;
        if (!load_ppm(p, w, h, rgb)) return false;
        const Stats s = stats_of(rgb, w, h);
        std::cout << "  [info] " << label << " mean=" << s.mean
                  << " dark=" << s.dark_ratio << "\n";
        return s.dark_ratio > 0.0002 && s.mean < 254.0;
    };
    check(variant_ppm(0xf2f5fa, 0x202020, "LIGHT", "04_theme_light.ppm"), "LIGHT variant render");
    check(variant_ppm(0xeee0c5, 0x5b4636, "SEPIA", "05_theme_sepia.ppm"), "SEPIA variant render");
    check(variant_ppm(0x23262b, 0xd8d8d8, "DARK", "06_theme_dark.ppm"), "DARK variant render");
    check(render::render_html_to_png(variant_html(0xf2f5fa, 0x202020, "LIGHT"),
                                     (out / "04_theme_light.png").string(), 640, 360),
          "LIGHT variant PNG export");

    if (g_fail) { std::cout << "test_headless_render: " << g_fail << " FAILED\n"; return 1; }
    std::cout << "test_headless_render: " << g_pass << " checks passed\n";
    return 0;
}
