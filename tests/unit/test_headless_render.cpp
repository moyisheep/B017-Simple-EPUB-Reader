// test_headless_render.cpp —— 离屏渲染通道回归（render-split-plan 步骤 5）
//
// 覆盖：
//   1. 基础 HTML → PPM / PNG 出图（通道冒烟）
//   2. 像素断言：非全白/全黑、正文笔画存在、亮度合理（防"空页/糊页"回归）
//   3. TXTBook 章节文本 → 离屏渲染（书源 HTML 路径）
//   4. data/_t3.html（kobo 克隆黄金样本，14pt + 嵌套结构）→ PNG 验收
//   5. 三配色变体（Light/Sepia/Dark 调色板）渲染差异
//   6. batch22：图片原语端到端（image_bytes_provider 注入 BMP → <img> → 像素验证）
//   7. batch22：原语直测（圆角矩形 / 多色线性渐变 / disc-circle-square 列表符号）
//
// 产物保留在输出目录（默认 <cwd>/test-output，SR_TEST_OUT 可覆盖）供人工检查，
// 测试自身不做任何删除。样本路径（仓库根 data/）由 argv[1] 或 SR_TESTDATA 指定（ctest 接线传入）。
#include "../Platform/OutputDir.h"
#include "../Render/HeadlessRenderer.h"
#include "../Render/SdlBackend.h"

#include "../Book/TxtBook.h"
#include "../Book/TextUtil.h"

#include <algorithm>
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
    return plat::output_dir("headless-render");
}

fs::path testdata_dir(const std::vector<std::string>& args) {
    if (args.size() > 1) return fs::path(args[1]);
    if (const char* env = std::getenv("SR_TESTDATA")) return fs::path(env);
#if defined(SR_TESTDATA_DIR)
    // 布局扁平化后样本在仓库根 data/；CMake 经 target_compile_definitions 注入绝对路径。
    return fs::path(SR_TESTDATA_DIR);
#else
    return fs::current_path() / "data";
#endif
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

// ---- batch22：图片 / 原语直测辅助 ----

// 像素断言（RGB/RGBA 通用）：逐通道 |actual-expected| <= tol
bool pixel_is(const std::uint8_t* data, int x, int y, int w, int channels,
              int r, int g, int b, int tol) {
    if (x < 0 || y < 0) return false;
    const std::size_t i = (static_cast<std::size_t>(y) * w + x) * channels;
    return std::abs(static_cast<int>(data[i + 0]) - r) <= tol &&
           std::abs(static_cast<int>(data[i + 1]) - g) <= tol &&
           std::abs(static_cast<int>(data[i + 2]) - b) <= tol;
}

// 像素亮度（用于 AA/墨量统计）
int lum_of(const std::uint8_t* data, int x, int y, int w, int channels) {
    const std::size_t i = (static_cast<std::size_t>(y) * w + x) * channels;
    return (data[i] + data[i + 1] + data[i + 2]) / 3;
}

// 手工构造 24 位 BMP（stb_image 内存解码支持）。测试 TU 不使用 stbi_write
// 生成编码图（stb_image_write 实现宏在 SkiaBackend.cpp 定义），BMP 头手写。
std::vector<std::uint8_t> make_solid_bmp(int w, int h,
                                         std::uint8_t r, std::uint8_t g, std::uint8_t b) {
    const int row_bytes = (w * 3 + 3) & ~3;      // 4 字节对齐
    const int data_size = row_bytes * h;
    const std::size_t file_size = 14 + 40 + static_cast<std::size_t>(data_size);
    std::vector<std::uint8_t> bmp(file_size, 0);
    auto put16 = [&](std::size_t o, std::uint16_t v) {
        bmp[o] = static_cast<std::uint8_t>(v & 0xFF);
        bmp[o + 1] = static_cast<std::uint8_t>(v >> 8);
    };
    auto put32 = [&](std::size_t o, std::uint32_t v) {
        bmp[o] = static_cast<std::uint8_t>(v & 0xFF);
        bmp[o + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
        bmp[o + 2] = static_cast<std::uint8_t>((v >> 16) & 0xFF);
        bmp[o + 3] = static_cast<std::uint8_t>((v >> 24) & 0xFF);
    };
    // BITMAPFILEHEADER（14B）
    bmp[0] = 'B'; bmp[1] = 'M';
    put32(2, static_cast<std::uint32_t>(file_size));
    put32(10, 54);                                // 像素数据偏移
    // BITMAPINFOHEADER（40B）
    put32(14, 40);
    put32(18, static_cast<std::uint32_t>(w));
    put32(22, static_cast<std::uint32_t>(h));
    put16(26, 1);                                 // planes
    put16(28, 24);                                // bpp
    put32(34, static_cast<std::uint32_t>(data_size));
    // 像素：bottom-up BGR
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const std::size_t o = 54 + static_cast<std::size_t>(h - 1 - y) * row_bytes +
                                  static_cast<std::size_t>(x) * 3;
            bmp[o + 0] = b; bmp[o + 1] = g; bmp[o + 2] = r;
        }
    return bmp;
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

    // ---- 1b. HTML 解析：XHTML 自闭合 <script/>/<style/> 不得吞掉正文 ----
    // 原 test_js_browser 的解析断言（JS 引擎退役后仍须成立）：脚本只参与解析、不执行，
    // 自闭合写法不能让后续正文丢失；<script> 正文也不能渲成页面文本。
    {
        const std::string xhtml_doc =
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
            "<!DOCTYPE html><html xmlns=\"http://www.w3.org/1999/xhtml\"><head>"
            "<title>t</title>"
            "<script type=\"text/javascript\" src=\"x.js\"/>"
            "<style type=\"text/css\">.k { color: #123456; }</style>"
            "</head><body style='background:#ffffff;padding:12px;'>"
            "<p style='font-size:28px;color:#202020'>kept text</p>"
            "<script>document.body.textContent = 'MUST NOT RUN';</script>"
            "</body></html>";
        const std::string empty_doc =
            "<html><body style='background:#ffffff;padding:12px;'></body></html>";
        const std::string xhtml_ppm = (out / "01b_xhtml_self_closing.ppm").string();
        const std::string empty_ppm = (out / "01b_empty_body.ppm").string();
        check(render::render_html_to_ppm(xhtml_doc, xhtml_ppm, 400, 200),
              "xhtml self-closing PPM render");
        check(render::render_html_to_ppm(empty_doc, empty_ppm, 400, 200),
              "empty body control PPM render");
        Stats xhtml_stats, empty_stats;
        {
            int w = 0, h = 0;
            std::vector<std::uint8_t> rgb;
            if (load_ppm(xhtml_ppm, w, h, rgb)) xhtml_stats = stats_of(rgb, w, h);
            w = h = 0;
            rgb.clear();
            if (load_ppm(empty_ppm, w, h, rgb)) empty_stats = stats_of(rgb, w, h);
        }
        check_page_pixels(xhtml_stats, "xhtml self-closing");
        check(empty_stats.dark_ratio < 0.0002, "empty body has no text strokes");
        check(xhtml_stats.dark_ratio > empty_stats.dark_ratio + 0.0002,
              "self-closing script/style keeps body text");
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
        {
            auto u8 = txt_path.generic_u8string();
            book_ok = tb.load(std::string(reinterpret_cast<const char*>(u8.data()), u8.size()));
        }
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

    // ---- 3. 黄金样本 data/_t3.html（kobo 克隆，14pt + 嵌套结构）→ PNG 验收 ----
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
        std::cout << "[SKIP] data/_t3.html not found at " << t3.string() << "\n";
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

    // ---- 5. batch22：图片原语端到端（provider 注入 → <img> → 像素验证） ----
    int provider_calls = 0;
    std::string last_url;
    const std::vector<std::uint8_t> red_bmp = make_solid_bmp(8, 8, 210, 30, 30);
    render::image_bytes_provider provider =
        [&](const std::string& url) -> std::vector<std::uint8_t> {
            ++provider_calls;
            last_url = url;
            if (url == "test://red") return red_bmp;
            return {};
        };
    const std::string img_html =
        "<html><body style='margin:10px;background:#ffffff;'>"
        "<img src='test://red' style='width:160px;height:90px;'></body></html>";
    const std::string img_ppm = (out / "07_image.ppm").string();
    check(render::render_html_to_ppm(img_html, img_ppm, 400, 300, provider),
          "image HTML PPM render (provider injected)");
    {
        int w = 0, h = 0;
        std::vector<std::uint8_t> rgb;
        check(load_ppm(img_ppm, w, h, rgb), "image PPM parseable");
        check(provider_calls >= 1 && last_url == "test://red",
              "image provider consulted (URL passed through)");
        // 图区（约 10,10..170,100）中心应为红——图区非空白；页边距保持白
        check(pixel_is(rgb.data(), 90, 55, w, 3, 200, 40, 40, 75),
              "image region painted (center reddish)");
        check(pixel_is(rgb.data(), 2, 2, w, 3, 255, 255, 255, 10),
              "page margin untouched (white)");
    }
    check(render::render_html_to_png(img_html, (out / "07_image.png").string(), 400, 300, provider),
          "image HTML PNG export");

    // ---- 6. batch22：无 provider 优雅降级（图片区保持背景，不崩溃） ----
    {
        provider_calls = 0;
        const std::string no_ppm = (out / "08_noimage.ppm").string();
        check(render::render_html_to_ppm(img_html, no_ppm, 400, 300),
              "no-provider render (graceful degradation)");
        int w = 0, h = 0;
        std::vector<std::uint8_t> rgb;
        check(load_ppm(no_ppm, w, h, rgb), "no-provider PPM parseable");
        check(pixel_is(rgb.data(), 90, 55, w, 3, 255, 255, 255, 10),
              "no-provider image area stays background");
        check(provider_calls == 0, "no-provider: provider never called");
    }

    // ---- 7. 原语直测（SdlRenderTarget 公开接口；AA 断言按 skia 口径放宽） ----
    // 顺序敏感：先画局部符号/圆角块（白底断言），最后画覆盖整幅的渐变。
    {
        auto rt = render::create_sdl_target(100, 100);
        rt->clear_background({ 255, 255, 255, 255 });
        auto rt_px = [&](int x, int y, int r, int g, int b, int tol) {
            return pixel_is(rt->rgba().data(), x, y, 100, 4, r, g, b, tol);
        };
        auto rt_lum = [&](int x, int y) {
            return lum_of(rt->rgba().data(), x, y, 100, 4);
        };

        // 列表符号：disc 实心圆 / circle 环 / square 方块
        litehtml::list_marker mk;
        // 上游 97a0c1ba：list_marker 的图片位改为 std::optional<uint_ptr> image_id，
        // 纯符号标记（disc/circle/square）不设它即走符号通道。
        mk.index = 0;
        mk.font = 0;
        mk.color = litehtml::web_color(0, 0, 0, 255);
        mk.marker_type = litehtml::list_style_type_disc;
        mk.pos = litehtml::position(0, 0, 20, 20);
        rt->draw_list_marker(mk);
        check(rt_px(10, 10, 0, 0, 0, 45), "list marker disc: center dark");
        check(rt_lum(1, 1) > 180, "list marker disc: corner outside radius blank");

        mk.marker_type = litehtml::list_style_type_circle;
        mk.pos = litehtml::position(30, 0, 20, 20);
        rt->draw_list_marker(mk);
        check(rt_lum(40, 10) > 180, "list marker circle: hollow center");
        check(rt_px(50, 10, 0, 0, 0, 60), "list marker circle: ring band dark");

        mk.marker_type = litehtml::list_style_type_square;
        mk.pos = litehtml::position(60, 0, 20, 20);
        rt->draw_list_marker(mk);
        check(rt_px(70, 10, 0, 0, 0, 45), "list marker square: center dark");
        check(rt_px(61, 1, 0, 0, 0, 45), "list marker square: corner dark (vs disc)");

        // 圆角矩形（batch7 缺口 #2）：40..90 方块，radius 12 → 中心红、角点白、
        // 角内缘（弧线内侧）红
        litehtml::background_layer layer;
        layer.border_box = litehtml::position(40, 40, 50, 50);
        layer.border_radius.top_left_x = 12;     layer.border_radius.top_left_y = 12;
        layer.border_radius.top_right_x = 12;    layer.border_radius.top_right_y = 12;
        layer.border_radius.bottom_right_x = 12; layer.border_radius.bottom_right_y = 12;
        layer.border_radius.bottom_left_x = 12;  layer.border_radius.bottom_left_y = 12;
        rt->draw_solid_fill(layer, litehtml::web_color(200, 30, 30, 255));
        check(rt_px(65, 65, 200, 30, 30, 25), "rounded rect: center filled");
        check(rt_lum(41, 41) > 150, "rounded rect: corner cut (outside arc)");
        check(rt_px(52, 42, 200, 30, 30, 60), "rounded rect: inside corner arc filled");

        // 多色线性渐变（batch7 缺口 #3）：红→绿→蓝 竖直覆盖整幅
        litehtml::background_layer lg;
        lg.border_box = litehtml::position(0, 0, 100, 100);
        litehtml::background_layer::linear_gradient g;
        g.start = litehtml::pointF(0.0f, 0.0f);
        g.end = litehtml::pointF(0.0f, 100.0f);
        g.color_points = {
            { 0.0f, litehtml::web_color(255, 0, 0, 255) },
            { 0.5f, litehtml::web_color(0, 255, 0, 255) },
            { 1.0f, litehtml::web_color(0, 0, 255, 255) },
        };
        rt->draw_linear_gradient(g, lg);
        check(rt_px(50, 3, 240, 15, 0, 60), "linear gradient: top red stop");
        check(rt_px(50, 50, 0, 250, 5, 60), "linear gradient: middle green stop");
        check(rt_px(50, 97, 0, 15, 240, 60), "linear gradient: bottom blue stop");
        check(rt_px(50, 25, 128, 128, 0, 70), "linear gradient: midpoint red-green blend");
    }

    // ---- 8. batch22：字号同源回归（batch7 缺口 #5 空格塌缩——词间距可见性） ----
    // text_width 与 draw_text 均以 create_font 登记字号光栅/测量：绘制出的词距
    // 不得吞并空格位。以行内多词文本的暗像素行统计近似验证（塌缩时词粘连成
    // 长笔画串，这里用 PPM 第一正文行做间隙存在性检查）。
    {
        const std::string space_html =
            "<html><body style='background:#ffffff;color:#000000;"
            "font-size:16px;padding:12px;'><p>aa bb cc dd ee</p></body></html>";
        const std::string sp_ppm = (out / "09_spaces.ppm").string();
        check(render::render_html_to_ppm(space_html, sp_ppm, 500, 200),
              "space-collapse regression render");
        int w = 0, h = 0;
        std::vector<std::uint8_t> rgb;
        if (load_ppm(sp_ppm, w, h, rgb)) {
            // 逐行统计“从暗到亮”的跳变次数：≥4 次说明至少 3 个词间隙可见
            int max_flips = 0;
            for (int y = 0; y < h; ++y) {
                int flips = 0;
                bool dark = false;
                for (int x = 0; x < w; ++x) {
                    const std::size_t i = (static_cast<std::size_t>(y) * w + x) * 3;
                    const int v = (rgb[i] + rgb[i + 1] + rgb[i + 2]) / 3;
                    const bool d = v < 128;
                    if (d != dark) { ++flips; dark = d; }
                }
                max_flips = std::max(max_flips, flips);
            }
            check(max_flips >= 8, "inter-word gaps visible (no space collapse)");
        } else {
            check(false, "space-collapse regression PPM parseable");
        }
    }

    if (g_fail) { std::cout << "test_headless_render: " << g_fail << " FAILED\n"; return 1; }
    std::cout << "test_headless_render: " << g_pass << " checks passed\n";
    return 0;
}
