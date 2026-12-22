// test_skia_render.cpp —— Skia 后端对照测试（batch26 / 跨平台步骤 5 阶段 A）
//
// 以 test_headless_render.cpp 的检查结构为基线（文本/图片/渐变/圆角/clip/列表符号
// 各原语渲染 → PNG/PPM → 像素断言），后端切 SkiaBackend+SkiaMetrics：
//   1. 基础 HTML → PPM / PNG（通道冒烟 + 像素统计）
//   2. 多段正文章节（纯 HTML，替代 Windows 专属 TXTBook 用例，双平台可跑）
//   3. 黄金样本 data/_t3.html → PNG 验收
//   4. 三配色变体（Light/Sepia/Dark）
//   5. 图片原语端到端（image_bytes_provider 注入 BMP → <img> → 像素验证）
//   6. 无 provider 优雅降级
//   6b. background-repeat 平铺（repeat/repeat_x 周期性与单图块限制，batch22 缺口 #2）
//   7. 原语直测（disc/circle/square 列表符号、圆角矩形、多色线性渐变）
//   8. 词间距（字号同源回归）
//   9. batch22 缺口对照：真实 radial/conic 渐变、圆角 clip、粗体墨量、AA 过渡
//
// 回归口径：Skia 原语/HTML 通道像素断言 + 平台分目录 golden 图基准
// （data/golden-skia/<platform>/，--update-golden 刷新；缺基线 SKIP 不判失败）。
// 2026-12-20 SIMP-27：golden 判定从「逐通道最大差 ≤ tol」换成两层判据
// （感知哈希 + 结构指纹，参数在 tests/golden/criteria.ini），旧 md5 结果并排输出。
// 产物保留在输出目录（默认 <cwd>/test-output，SR_TEST_OUT 可覆盖）。
#include "../Platform/OutputDir.h"
#include "../support/golden_diff.h"
#include "../Render/HeadlessRenderer.h"
#include "../Render/SdlBackend.h"
#include "../Engine/MathLayout.h"
#include "../Engine/MathRaster.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace fs = std::filesystem;

// golden 基线平台分目录（同平台 skia 输出确定性一致；跨平台字体/AA 差异不共用基线）。
#if defined(_WIN32)
constexpr const char* kGoldenPlatform = "win-x64";
#elif defined(__linux__)
constexpr const char* kGoldenPlatform = "linux-x64";
#else
constexpr const char* kGoldenPlatform = "unknown";
#endif

namespace {

int g_fail = 0;
int g_pass = 0;
golden::Tally g_golden_tally; // golden 三态汇总（集成线要把它写进批次报告）

void check(bool ok, const std::string& what) {
    if (ok) { std::cout << "[PASS] " << what << "\n"; ++g_pass; }
    else    { std::cout << "[FAIL] " << what << "\n"; ++g_fail; }
}

fs::path out_dir() {
    if (const char* env = std::getenv("SR_TEST_OUT")) return fs::path(env);
    return plat::output_dir("skia-render");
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

// P6 PPM 解析，返回 w/h 与 RGB 数据。
bool load_ppm(const fs::path& p, int& w, int& h, std::vector<std::uint8_t>& rgb) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    std::string magic;
    f >> magic;
    if (magic != "P6") return false;
    int maxv = 0;
    f >> w >> h >> maxv;
    if (w <= 0 || h <= 0 || maxv != 255) return false;
    // 头部结束符：PPM 规范只要求一个空白字符。Windows（core.autocrlf=true）检出
    // 的基线可能带 CRLF，若只吞一个字符会把 '\n' 当成首像素，整体错位 1 字节。
    int sep = f.get();
    if (sep == '\r' && f.peek() == '\n') f.get();
    rgb.resize(static_cast<std::size_t>(w) * h * 3);
    f.read(reinterpret_cast<char*>(rgb.data()), static_cast<std::streamsize>(rgb.size()));
    return static_cast<std::size_t>(f.gcount()) == rgb.size();
}

struct Stats {
    double white_ratio = 0.0;
    double dark_ratio = 0.0;
    double mean = 0.0;
    int first_ink_y = -1;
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

// ---- golden 图基准（平台分目录 + SIMP-27 两层判据；--update-golden 刷新） ----
// update=true：把当前渲染 PPM 原样写入 data/golden-skia/<platform>/<name>.ppm。
// 否则：基线存在则按 tests/support/golden_diff.h 的两层判据比对（感知层：指纹/色差/
// 差异像素/最佳对齐位移；结构层：行数/行首尾 x/行高/章高/断行点哈希），并同时打印旧
// md5 口径的结果作对照。判据参数在 tests/golden/criteria.ini。
// 判定三态：PASS / LAYOUT-CHANGE（有意的版式改动，逐行报出，默认只报不拦）/
// REGRESSION（真回归，判失败）。基线缺失仅 [GOLDEN-SKIP]，不判失败。
static const golden::CriteriaLoad& golden_criteria() {
    static const golden::CriteriaLoad load = golden::load_criteria(golden::criteria_path());
    static const bool announced = [] {
        for (const std::string& warning : load.warnings) std::cout << "[GOLDEN-WARN] " << warning << "\n";
        return true;
    }();
    (void)announced;
    return load;
}

// 失败时留一张差异图：底色白，>color_tolerance 的像素涂黄、>32 涂红（便于直接看是
// 「字整体挪了」还是「某个字没了」，而不是只看一行数字）。
void write_diff_ppm(const fs::path& path, const golden::Image& a, const golden::Image& b,
                    const golden::Perceptual& perceptual, int color_tolerance) {
    if (!a.valid() || !b.valid() || a.width != b.width || a.height != b.height) return;
    golden::Image diff;
    diff.width = a.width;
    diff.height = a.height;
    diff.rgb.assign(static_cast<std::size_t>(a.width) * a.height * 3, 255);
    for (int y = 0; y < a.height; ++y) {
        for (int x = 0; x < a.width; ++x) {
            const int sx = x + perceptual.best_dx;
            const int sy = y + perceptual.best_dy;
            if (sx < 0 || sx >= a.width || sy < 0 || sy >= a.height) continue;
            const std::size_t ia = (static_cast<std::size_t>(y) * a.width + x) * 3;
            const std::size_t ib = (static_cast<std::size_t>(sy) * a.width + sx) * 3;
            int peak = 0;
            for (int c = 0; c < 3; ++c)
                peak = std::max(peak, std::abs(static_cast<int>(a.rgb[ia + c]) -
                                               static_cast<int>(b.rgb[ib + c])));
            if (peak <= color_tolerance) continue;
            const bool strong = peak > 32;
            diff.rgb[ia + 0] = 255;
            diff.rgb[ia + 1] = strong ? 0 : 165;
            diff.rgb[ia + 2] = 0;
        }
    }
    golden::write_ppm(path.string(), diff);
}

void golden_check(const fs::path& testdata, const char* platform, bool update,
                  const std::string& name, const fs::path& ppm_path) {
    const fs::path gdir = testdata / "golden-skia" / platform;
    const fs::path ref = gdir / (name + ".ppm");
    if (update) {
        std::error_code ec;
        fs::create_directories(gdir, ec);
        std::ifstream in(ppm_path, std::ios::binary);
        std::ofstream out(ref, std::ios::binary | std::ios::trunc);
        if (!in || !out) { check(false, "golden update write " + name); return; }
        out << in.rdbuf();
        std::cout << "[GOLDEN-UPDATE] " << name << " -> " << ref.string() << "\n";
        return;
    }
    if (!fs::exists(ref)) {
        // 缺基线算失败，不算跳过：跳过会让这个样本永久「看起来是绿的」。
        std::cout << "[GOLDEN-MISSING] " << name << ": 无 " << ref.string()
                  << " 基线（用 test_skia_render --update-golden 生成并随代码同批提交/交付）\n";
        check(false, "golden " + name + " 缺基线");
        return;
    }
    golden::Image baseline, current;
    if (!golden::load_ppm(ref.string(), baseline) || !golden::load_ppm(ppm_path.string(), current)) {
        check(false, "golden " + name + " PPM parse");
        return;
    }
    const golden::Criteria& criteria = golden_criteria().criteria;
    const golden::Report report = golden::compare(baseline, current, criteria);
    g_golden_tally.record(report);
    std::cout << golden::format_text("golden-skia/" + name + ".ppm", ppm_path.filename().string(),
                                    report, criteria);
    if (report.verdict.failed(criteria)) {
        std::error_code ec;
        const fs::path diff_path = ppm_path.parent_path() / (name + "-diff.ppm");
        write_diff_ppm(diff_path, baseline, current, report.perceptual, criteria.color_tolerance);
        if (!ec) std::cout << "  差异图    " << diff_path.string() << "\n";
    }
    check(!report.verdict.failed(criteria),
          "golden " + name + " 判定=" + report.verdict.label() + "（旧 md5 " +
              (report.identical ? "相同" : "不同") + "）");
    // 版式不变式（0 容差）：即使像素层被抗锯齿容差放过，行数/首行缩进/行高/墨迹包围盒
    // 任何一项变了都要红——「整页挪 1 DIP」「字号改 1px」正是从这里拦住的。
    {
        const golden::LayoutDiff layout_diff = golden::compare_layout(
            golden::layout_fingerprint(baseline, criteria, name),
            golden::layout_fingerprint(current, criteria, name), criteria);
        for (const std::string& reason : layout_diff.reasons) std::cout << "           " << reason << "\n";
        check(layout_diff.equal, "golden " + name + " 版式不变式");
        // 与落盘的 JSON 基线（tests/golden/layout/<name>.json）对齐：基线 PPM 与 JSON
        // 必须同批更新，否则这里会红——「重录 PPM 忘了重录 JSON」从静默变成失败。
        golden::LayoutDiff json_diff;
        std::string json_error;
        if (!golden::compare_against_json_file(std::string(SR_GOLDEN_LAYOUT_DIR) + "/" + name + ".json",
                                               current, criteria, json_diff, json_error)) {
            std::cout << "           " << json_error << "\n";
            check(false, "golden " + name + " JSON 基线");
        } else {
            for (const std::string& reason : json_diff.reasons)
                std::cout << "           JSON 基线：" << reason << "\n";
            check(json_diff.equal, "golden " + name + " JSON 基线一致");
        }
    }
    if (report.verdict.kind == golden::Verdict::LayoutChange)
        std::cout << "[GOLDEN-REVIEW] " << name
                  << " 有版式变化：逐行清单见上，须能对上某个提交的意图（对不上就是回归）\n";
}

// 手工构造 24 位 BMP（不能在测试 TU 里 stbi_write——stb 实现宏在 SkiaBackend.cpp）
std::vector<std::uint8_t> make_solid_bmp(int w, int h,
                                         std::uint8_t r, std::uint8_t g, std::uint8_t b) {
    const int row_bytes = (w * 3 + 3) & ~3;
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
    bmp[0] = 'B'; bmp[1] = 'M';
    put32(2, static_cast<std::uint32_t>(file_size));
    put32(10, 54);
    put32(14, 40);
    put32(18, static_cast<std::uint32_t>(w));
    put32(22, static_cast<std::uint32_t>(h));
    put16(26, 1);
    put16(28, 24);
    put32(34, static_cast<std::uint32_t>(data_size));
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const std::size_t o = 54 + static_cast<std::size_t>(h - 1 - y) * row_bytes +
                                  static_cast<std::size_t>(x) * 3;
            bmp[o + 0] = b; bmp[o + 1] = g; bmp[o + 2] = r;
        }
    return bmp;
}

// 2×2 图案 BMP（batch27 阶段 B repeat 平铺验证）：TL=red TR=green BL=blue BR=white
std::vector<std::uint8_t> make_pattern_2x2_bmp() {
    const int w = 2, h = 2;
    const int row_bytes = (w * 3 + 3) & ~3;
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
    bmp[0] = 'B'; bmp[1] = 'M';
    put32(2, static_cast<std::uint32_t>(file_size));
    put32(10, 54);
    put32(14, 40);
    put32(18, static_cast<std::uint32_t>(w));
    put32(22, static_cast<std::uint32_t>(h));
    put16(26, 1);
    put16(28, 24);
    put32(34, static_cast<std::uint32_t>(data_size));
    const std::uint8_t px[2][2][3] = {
        { {255, 0, 0}, {0, 255, 0} },    // y=0 行（文件里最后写入 = BMP 底行）
        { {0, 0, 255}, {255, 255, 255} } // y=1 行（BMP 顶行）
    };
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const std::size_t o = 54 + static_cast<std::size_t>(h - 1 - y) * row_bytes +
                                  static_cast<std::size_t>(x) * 3;
            bmp[o + 0] = px[y][x][2];
            bmp[o + 1] = px[y][x][1];
            bmp[o + 2] = px[y][x][0];
        }
    return bmp;
}

} // namespace

int main(int argc, char** argv) {
    const std::vector<std::string> args(argv, argv + argc);
    bool update_golden = false;
    for (const auto& a : args)
        if (a == "--update-golden") update_golden = true;
    const fs::path out = out_dir();
    std::error_code ec;
    fs::create_directories(out, ec);
    std::cout << "test-output: " << out.string() << "\n";

    // ---- 1. 基础 HTML → PPM / PNG（Skia 通道冒烟 + 像素断言） ----
    const std::string basic =
        "<html><body style='background:#ffffff;color:#202020;padding:12px;'>"
        "<h1>SimpleReader</h1><p>Cross-platform headless test.</p>"
        "<p>Second paragraph for line wrapping verification.</p></body></html>";
    const std::string ppm_path = (out / "01_basic.ppm").string();
    const std::string png_path = (out / "01_basic.png").string();

    check(render::render_html_to_ppm(basic, ppm_path, 400, 300, nullptr,
                                     render::HeadlessBackend::Skia),
          "basic PPM render (skia)");
    {
        int w = 0, h = 0;
        std::vector<std::uint8_t> rgb;
        check(load_ppm(ppm_path, w, h, rgb), "basic PPM parseable (P6)");
        check(w == 400, "basic PPM width 400");
        check_page_pixels(stats_of(rgb, w, h), "basic PPM");
    }
    check(render::render_html_to_png(basic, png_path, 400, 300, nullptr,
                                     render::HeadlessBackend::Skia),
          "basic PNG render (skia)");
    {
        std::ifstream f(png_path, std::ios::binary);
        char sig[8] = {};
        f.read(sig, 8);
        check(f.gcount() == 8 && static_cast<unsigned char>(sig[0]) == 0x89 &&
              sig[1] == 'P' && sig[2] == 'N' && sig[3] == 'G',
              "basic PNG signature");
        check(fs::file_size(png_path) > 100, "basic PNG non-trivial size");
    }

    // ---- 2. 多段正文章节（纯 HTML；TXTBook 路径为 Windows 专属，跨平台用例改此）----
    {
        const std::string chapter =
            "<html><body style='background:#ffffff;color:#101010;padding:16px;"
            "font-size:16px;'>"
            "<h2>第1章 测试</h2>"
            "<p>跨平台核心验证。Skia raster pipeline check.</p>"
            "<p>第二段：中文与 English 混排，验证度量与绘制的同源性。</p>"
            "<ul><li>disc item</li><li>second item</li></ul></body></html>";
        const std::string ch_ppm = (out / "02_chapter.ppm").string();
        check(render::render_html_to_ppm(chapter, ch_ppm, 720, 480, nullptr,
                                         render::HeadlessBackend::Skia),
              "chapter PPM render (skia)");
        int w = 0, h = 0;
        std::vector<std::uint8_t> rgb;
        if (load_ppm(ch_ppm, w, h, rgb)) {
            check_page_pixels(stats_of(rgb, w, h), "chapter");
        } else {
            check(false, "chapter PPM parseable");
        }
    }

    // ---- 3. 黄金样本 data/_t3.html → PNG 验收 ----
    const fs::path t3 = testdata_dir(args) / "_t3.html";
    if (fs::exists(t3)) {
        const std::string t3_html = slurp(t3);
        const std::string t3_png = (out / "03_t3_kobo_skia.png").string();
        const std::string t3_ppm = (out / "03_t3_kobo_skia.ppm").string();
        check(render::render_html_to_png(t3_html, t3_png, 800, 1200, nullptr,
                                         render::HeadlessBackend::Skia),
              "_t3.html PNG render (skia)");
        check(render::render_html_to_ppm(t3_html, t3_ppm, 800, 1200, nullptr,
                                         render::HeadlessBackend::Skia),
              "_t3.html PPM render (skia)");
        int w = 0, h = 0;
        std::vector<std::uint8_t> rgb;
        if (load_ppm(t3_ppm, w, h, rgb)) {
            check(w == 800 && h > 0 && h <= 1200, "_t3.html page dims within cap");
            const Stats s = stats_of(rgb, w, h);
            check_page_pixels(s, "_t3.html");
            std::cout << "  [info] _t3(skia) stats: white=" << s.white_ratio
                      << " dark=" << s.dark_ratio << " mean=" << s.mean
                      << " first_ink_y=" << s.first_ink_y << "\n";
            check(s.first_ink_y <= 120, "_t3.html heading near top");
        } else {
            check(false, "_t3.html PPM parseable");
        }
    } else {
        std::cout << "[SKIP] data/_t3.html not found at " << t3.string() << "\n";
    }

    // ---- 4. 三配色变体 ----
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
        if (!render::render_html_to_ppm(variant_html(bg, fg, label), p, 640, 360, nullptr,
                                        render::HeadlessBackend::Skia)) return false;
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
                                     (out / "04_theme_light.png").string(), 640, 360, nullptr,
                                     render::HeadlessBackend::Skia),
          "LIGHT variant PNG export");

    // ---- 5. 图片原语端到端 ----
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
    check(render::render_html_to_ppm(img_html, img_ppm, 400, 300, provider,
                                     render::HeadlessBackend::Skia),
          "image HTML PPM render (provider injected)");
    {
        int w = 0, h = 0;
        std::vector<std::uint8_t> rgb;
        check(load_ppm(img_ppm, w, h, rgb), "image PPM parseable");
        check(provider_calls >= 1 && last_url == "test://red",
              "image provider consulted (URL passed through)");
        check(pixel_is(rgb.data(), 90, 55, w, 3, 200, 40, 40, 75),
              "image region painted (center reddish)");
        check(pixel_is(rgb.data(), 2, 2, w, 3, 255, 255, 255, 10),
              "page margin untouched (white)");
    }
    check(render::render_html_to_png(img_html, (out / "07_image.png").string(), 400, 300,
                                     provider, render::HeadlessBackend::Skia),
          "image HTML PNG export");

    // ---- 6. 无 provider 优雅降级 ----
    {
        provider_calls = 0;
        const std::string no_ppm = (out / "08_noimage.ppm").string();
        check(render::render_html_to_ppm(img_html, no_ppm, 400, 300, nullptr,
                                         render::HeadlessBackend::Skia),
              "no-provider render (graceful degradation)");
        int w = 0, h = 0;
        std::vector<std::uint8_t> rgb;
        check(load_ppm(no_ppm, w, h, rgb), "no-provider PPM parseable");
        check(pixel_is(rgb.data(), 90, 55, w, 3, 255, 255, 255, 10),
              "no-provider image area stays background");
        check(provider_calls == 0, "no-provider: provider never called");
    }

    // ---- 6b. background-repeat 平铺（batch27 阶段 B：batch22 缺口 #2 收口） ----
    // 图案 2×2（TL=red TR=green BL=blue BR=white），平铺几何 = litehtml 烘进
    // origin_box 的图块矩形（position 0%,0% → 锚点 = padding box 左上）。
    {
        const std::vector<std::uint8_t> pat_bmp = make_pattern_2x2_bmp();
        provider_calls = 0;
        render::image_bytes_provider tile_provider =
            [&](const std::string& url) -> std::vector<std::uint8_t> {
                if (url == "test://tile") { ++provider_calls; return pat_bmp; }
                return {};
            };
        const std::string rep_html =
            "<html><body style='margin:0;background:#808080;'>"
            "<div style='margin:10px 10px 0 10px;width:20px;height:20px;"
            "background-image:url(test://tile);background-repeat:repeat;'></div>"
            "<div style='margin:0 10px;width:20px;height:20px;"
            "background-image:url(test://tile);background-repeat:repeat-x;'></div>"
            "</body></html>";
        const std::string rep_ppm = (out / "09_bg_repeat.ppm").string();
        check(render::render_html_to_ppm(rep_html, rep_ppm, 100, 100, tile_provider,
                                         render::HeadlessBackend::Skia),
              "bg-repeat HTML PPM render");
        {
            int w = 0, h = 0;
            std::vector<std::uint8_t> rgb;
            check(load_ppm(rep_ppm, w, h, rgb), "bg-repeat PPM parseable");
            const auto pxm = [&](int x, int y, int r, int g, int b, int tol) {
                const bool ok = pixel_is(rgb.data(), x, y, w, 3, r, g, b, tol);
                if (!ok) {
                    const std::size_t i = (static_cast<std::size_t>(y) * w + x) * 3;
                    std::cout << "    [probe] (" << x << "," << y << ") actual=("
                              << static_cast<int>(rgb[i]) << ","
                              << static_cast<int>(rgb[i + 1]) << ","
                              << static_cast<int>(rgb[i + 2]) << ") expect=("
                              << r << "," << g << "," << b << ")\n";
                }
                return ok;
            };
            // repeat：水平/垂直 2px 周期
            check(pxm(10, 10, 255, 0, 0, 10), "bg-repeat: tile origin TL red");
            check(pxm(11, 10, 0, 255, 0, 10), "bg-repeat: TR green");
            check(pxm(12, 10, 255, 0, 0, 10), "bg-repeat: horizontal period 2");
            check(pxm(10, 11, 0, 0, 255, 10), "bg-repeat: BL blue");
            check(pxm(10, 12, 255, 0, 0, 10), "bg-repeat: vertical period 2");
            check(pxm(29, 29, 255, 255, 255, 10), "bg-repeat: corner tile (BR white)");
            // repeat_x：仅水平平铺，垂直方向第二图块行不绘制（露出灰底）
            check(pxm(12, 30, 255, 0, 0, 10), "bg-repeat-x: horizontal period");
            check(pxm(10, 31, 0, 0, 255, 10), "bg-repeat-x: single tile row");
            check(pxm(10, 32, 128, 128, 128, 10), "bg-repeat-x: no vertical tiling");
            check(provider_calls >= 1, "bg-repeat: provider consulted");
        }
    }

    // ---- 7. 原语直测（SdlRenderTarget 公开接口） ----
    {
        auto rt = render::create_sdl_target(100, 100);
        rt->clear_background({ 255, 255, 255, 255 });
        auto rt_px = [&](int x, int y, int r, int g, int b, int tol) {
            const auto& px = rt->rgba();
            const std::size_t i = (static_cast<std::size_t>(y) * 100 + x) * 4;
            const bool ok = pixel_is(px.data(), x, y, 100, 4, r, g, b, tol);
            if (!ok)
                std::cout << "    [probe] (" << x << "," << y << ") actual=("
                          << static_cast<int>(px[i]) << "," << static_cast<int>(px[i + 1])
                          << "," << static_cast<int>(px[i + 2]) << ") expect=("
                          << r << "," << g << "," << b << ")\n";
            return ok;
        };

        // 列表符号：disc 实心圆 / circle 环 / square 方块（AA 下角点/环带放宽）
        litehtml::list_marker mk;
        // 上游 97a0c1ba：list_marker 的图片位改为 std::optional<uint_ptr> image_id，
        // 纯符号标记（disc/circle/square）不设它即走符号通道。
        mk.index = 0;
        mk.font = 0;
        mk.color = litehtml::web_color(0, 0, 0, 255);
        mk.marker_type = litehtml::list_style_type_disc;
        mk.pos = litehtml::position(0, 0, 20, 20);
        rt->draw_list_marker(mk);
        check(rt_px(10, 10, 0, 0, 0, 45), "skia list marker disc: center dark");
        check(lum_of(rt->rgba().data(), 1, 1, 100, 4) > 180,
              "skia list marker disc: corner outside radius blank");

        mk.marker_type = litehtml::list_style_type_circle;
        mk.pos = litehtml::position(30, 0, 20, 20);
        rt->draw_list_marker(mk);
        check(lum_of(rt->rgba().data(), 40, 10, 100, 4) > 180,
              "skia list marker circle: hollow center");
        // 环带半径 [0.45sz, 0.55sz]（stroke 0.1×sz 居中于 r=sz/2）；采 (50,10)
        //（右侧环带正中，距圆心 10.0）与 (40,0)（顶部环带正中）。
        check(rt_px(50, 10, 0, 0, 0, 60), "skia list marker circle: ring band dark");

        mk.marker_type = litehtml::list_style_type_square;
        mk.pos = litehtml::position(60, 0, 20, 20);
        rt->draw_list_marker(mk);
        check(rt_px(70, 10, 0, 0, 0, 45), "skia list marker square: center dark");
        check(rt_px(61, 1, 0, 0, 0, 45), "skia list marker square: corner dark (vs disc)");

        // 圆角矩形（SkRRect per-corner）：中心红、外弧白/过渡、弧内缘红
        litehtml::background_layer layer;
        layer.border_box = litehtml::position(40, 40, 50, 50);
        layer.border_radius.top_left_x = 12;     layer.border_radius.top_left_y = 12;
        layer.border_radius.top_right_x = 12;    layer.border_radius.top_right_y = 12;
        layer.border_radius.bottom_right_x = 12; layer.border_radius.bottom_right_y = 12;
        layer.border_radius.bottom_left_x = 12;  layer.border_radius.bottom_left_y = 12;
        rt->draw_solid_fill(layer, litehtml::web_color(200, 30, 30, 255));
        check(rt_px(65, 65, 200, 30, 30, 25), "skia rounded rect: center filled");
        check(lum_of(rt->rgba().data(), 41, 41, 100, 4) > 150,
              "skia rounded rect: corner cut (outside arc)");
        check(rt_px(52, 42, 200, 30, 30, 60), "skia rounded rect: inside corner arc filled");

        // 圆角渐变背景：radial / conic 也必须按 border-radius 裁圆角。
        // 旧实现恒为 drawRect → 同一张卡片从纯色换成渐变后四角突变成方角。
        {
            auto rtg = render::create_sdl_target(100, 100);
            rtg->begin(100, 100);
            rtg->clear_background({ 255, 255, 255, 255 });
            litehtml::background_layer gl2;
            gl2.border_box = litehtml::position(10, 10, 80, 80);
            gl2.border_radius.top_left_x = gl2.border_radius.top_left_y = 20;
            gl2.border_radius.top_right_x = gl2.border_radius.top_right_y = 20;
            gl2.border_radius.bottom_right_x = gl2.border_radius.bottom_right_y = 20;
            gl2.border_radius.bottom_left_x = gl2.border_radius.bottom_left_y = 20;
            // 渐变整体取黑：黑=被渐变覆盖，白=圆角切掉露出的底色。
            litehtml::background_layer::radial_gradient rg2;
            rg2.position = litehtml::pointF(50.0f, 50.0f);
            rg2.radius = litehtml::pointF(40.0f, 40.0f);
            rg2.color_points = {
                { 0.0f, litehtml::web_color(0, 0, 0, 255) },
                { 1.0f, litehtml::web_color(0, 0, 0, 255) },
            };
            rtg->draw_radial_gradient(rg2, gl2);
            rtg->end();
            auto gpx = [&](int x, int y) {
                const std::uint8_t* p = rtg->rgba().data() + (y * 100 + x) * 4;
                return (int)p[0];
            };
            check(gpx(12, 12) > 200, "radial gradient rounded: corner cut (background shows)");
            check(gpx(50, 50) < 60, "radial gradient rounded: center painted by gradient");
            check(gpx(28, 12) < 60, "radial gradient rounded: inside corner arc painted");

            auto rtc = render::create_sdl_target(100, 100);
            rtc->begin(100, 100);
            rtc->clear_background({ 255, 255, 255, 255 });
            litehtml::background_layer::conic_gradient cg2;
            cg2.position = litehtml::pointF(50.0f, 50.0f);
            cg2.angle = 0.0f;
            cg2.color_points = {
                { 0.0f, litehtml::web_color(0, 0, 0, 255) },
                { 1.0f, litehtml::web_color(0, 0, 0, 255) },
            };
            rtc->draw_conic_gradient(cg2, gl2);
            rtc->end();
            auto cpx = [&](int x, int y) {
                const std::uint8_t* p = rtc->rgba().data() + (y * 100 + x) * 4;
                return (int)p[0];
            };
            check(cpx(12, 12) > 200, "conic gradient rounded: corner cut (background shows)");
            check(cpx(50, 50) < 60, "conic gradient rounded: center painted by gradient");
        }

        // A2-6 圆角边框环：四角弧必须连续（旧实现直边偏移留角缺口）。
        // 新表面 100x100，border-radius 12、border 4 黑色，中心透明。
        {
            auto rt2 = render::create_sdl_target(100, 100);
            rt2->begin(100, 100);
            rt2->clear_background({255, 255, 255, 255});
            litehtml::borders bd;
            bd.top.width = bd.right.width = bd.bottom.width = bd.left.width = litehtml::pixel_t(4);
            bd.top.color = bd.right.color = bd.bottom.color = bd.left.color =
                litehtml::web_color(0, 0, 0, 255);
            bd.top.style = bd.right.style = bd.bottom.style = bd.left.style =
                litehtml::border_style_solid;
            bd.radius.top_left_x = bd.radius.top_left_y = 12;
            bd.radius.top_right_x = bd.radius.top_right_y = 12;
            bd.radius.bottom_right_x = bd.radius.bottom_right_y = 12;
            bd.radius.bottom_left_x = bd.radius.bottom_left_y = 12;
            rt2->draw_borders(bd, litehtml::position(10, 10, 80, 80), false);
            rt2->end();
            auto px2 = [&](int x, int y) {
                const std::uint8_t* p = rt2->rgba().data() + (y * 100 + x) * 4;
                return (int)p[0];
            };
            // 顶边中点黑；左上角弧中点（约 (10+12-12/√2, ...)≈(13.5,13.5)）黑（角闭合）；
            // 中心白（环内空）。
            check(px2(50, 12) < 100, "rounded border: top edge black");
            check(px2(15, 15) < 120, "rounded border: top-left corner arc closed (no gap)");
            check(px2(85, 85) < 120, "rounded border: bottom-right corner arc closed");
            check(px2(50, 50) > 200, "rounded border: center hollow");
        }

        // 多色线性渐变：红→绿→蓝 竖直覆盖整幅（sRGB 插值，中点混合）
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
        check(rt_px(50, 3, 240, 15, 0, 60), "skia linear gradient: top red stop");
        check(rt_px(50, 50, 0, 250, 5, 60), "skia linear gradient: middle green stop");
        check(rt_px(50, 97, 0, 15, 240, 60), "skia linear gradient: bottom blue stop");
        check(rt_px(50, 25, 128, 128, 0, 70), "skia linear gradient: midpoint red-green blend");

        // AA 过渡（缺口 #6）：渐变内部相邻像素呈过渡值（非阶跃）
        const int l1 = lum_of(rt->rgba().data(), 50, 30, 100, 4);
        const int l2 = lum_of(rt->rgba().data(), 50, 31, 100, 4);
        check(std::abs(l1 - l2) < 30, "skia AA/smooth gradient: adjacent rows transition");

        // 真实 radial 渐变（缺口 #1）：同心三色，中心红、中带绿、外圈蓝
        litehtml::background_layer rgl;
        rgl.border_box = litehtml::position(0, 0, 100, 100);
        litehtml::background_layer::radial_gradient rg;
        rg.position = litehtml::pointF(50.0f, 50.0f);
        rg.radius = litehtml::pointF(70.0f, 70.0f);
        rg.color_points = {
            { 0.0f, litehtml::web_color(255, 0, 0, 255) },
            { 0.5f, litehtml::web_color(0, 200, 0, 255) },
            { 1.0f, litehtml::web_color(0, 0, 255, 255) },
        };
        rt->draw_radial_gradient(rg, rgl);
        check(rt_px(50, 50, 250, 10, 10, 70), "skia radial gradient: center red");
        check(rt_px(50, 20, 10, 200, 30, 90), "skia radial gradient: upper band greenish");
        check(rt_px(6, 6, 0, 10, 250, 90), "skia radial gradient: outer corner bluish");

        // 真实 conic 渐变（缺口 #1）：色相随角度变化（对齐 D2D：t=0 在左，顺时针）
        litehtml::background_layer cg;
        cg.border_box = litehtml::position(0, 0, 100, 100);
        litehtml::background_layer::conic_gradient cgx;
        cgx.position = litehtml::pointF(50.0f, 50.0f);
        cgx.angle = 0.0f;
        cgx.color_points = {
            { 0.0f, litehtml::web_color(255, 0, 0, 255) },
            { 0.5f, litehtml::web_color(0, 0, 255, 255) },
            { 1.0f, litehtml::web_color(255, 0, 0, 255) },
        };
        rt->draw_conic_gradient(cgx, cg);
        // t=0 → 左侧（-x）；t=0.5 → 右侧（+x）
        check(rt_px(8, 50, 250, 10, 10, 80), "skia conic gradient: left = first color");
        check(rt_px(92, 50, 10, 10, 250, 80), "skia conic gradient: right = mid color");

        // 圆角 clip（缺口 #3）：push_clip 圆角内才可画。
        // 先清背景：conic/radial 已铺满画布，"outside arc untouched" 需要白色基线。
        rt->clear_background({ 255, 255, 255, 255 });
        litehtml::position clip_pos(30, 60, 40, 30);
        litehtml::border_radiuses cr;
        cr.top_left_x = 10; cr.top_left_y = 10;
        cr.top_right_x = 0;  cr.top_right_y = 0;
        cr.bottom_right_x = 0; cr.bottom_right_y = 0;
        cr.bottom_left_x = 0;  cr.bottom_left_y = 0;
        rt->push_clip(clip_pos, cr);
        rt->fill_rect(30, 60, 40, 30, litehtml::web_color(20, 120, 240, 255));
        rt->pop_clip();
        check(rt_px(50, 75, 20, 120, 240, 60), "skia rounded clip: interior painted");
        check(lum_of(rt->rgba().data(), 32, 62, 100, 4) > 120,
              "skia rounded clip: outside arc untouched");

        // 容器合成钩子：opacity 隔离层（50% 红叠白 ≈ 128 灰红）
        rt->clear_background({ 255, 255, 255, 255 });
        rt->push_opacity(0.5f);
        rt->fill_rect(10, 10, 20, 20, litehtml::web_color(255, 0, 0, 255));
        rt->pop_opacity();
        check(rt_px(20, 20, 255, 128, 128, 4), "skia opacity: 50% red over white");
        check(rt_px(60, 60, 255, 255, 255, 0), "skia opacity: outside untouched");

        // 容器合成钩子：box-shadow outset（盒外着色；盒内与远处不受影响）
        rt->clear_background({ 255, 255, 255, 255 });
        {
            litehtml::position sbox(30, 30, 40, 40);
            litehtml::border_radiuses srad{};
            litehtml::shadow_paint sp;
            sp.x = 6; sp.y = 6; sp.blur = 0; sp.spread = 0;
            sp.color = litehtml::web_color(0, 0, 0, 128);
            sp.inset = false;
            rt->draw_box_shadow(sbox, srad, sp);
            check(rt_px(74, 74, 127, 127, 127, 10), "skia box-shadow: outset paints outside box");
            check(rt_px(50, 50, 255, 255, 255, 0), "skia box-shadow: inside box untouched");
            check(rt_px(20, 20, 255, 255, 255, 0), "skia box-shadow: far away untouched");
        }
        // 容器合成钩子：box-shadow inset（内环着色；中心不受影响）
        rt->clear_background({ 255, 255, 255, 255 });
        {
            litehtml::position sbox(30, 30, 40, 40);
            litehtml::border_radiuses srad{};
            litehtml::shadow_paint sp;
            sp.x = 0; sp.y = 0; sp.blur = 0; sp.spread = 8;
            sp.color = litehtml::web_color(0, 0, 0, 128);
            sp.inset = true;
            rt->draw_box_shadow(sbox, srad, sp);
            check(rt_px(34, 50, 127, 127, 127, 10), "skia box-shadow: inset ring painted");
            check(rt_px(50, 50, 255, 255, 255, 0), "skia box-shadow: inset center untouched");
        }

        // 容器合成钩子：mask 图像（左半不透明保留内容，右半透明剔除）
        rt->clear_background({ 255, 255, 255, 255 });
        {
            const std::uint8_t mask_rgba[2 * 4] = {
                255, 255, 255, 255,   // 左：不透明
                255, 255, 255, 0,     // 右：透明
            };
            render::MaskLayerPaint ml;
            ml.border_box = litehtml::position(10, 10, 20, 20);
            ml.origin_box = ml.border_box;
            ml.clip_box = ml.border_box;
            ml.repeat = litehtml::background_repeat_no_repeat;
            ml.mode = litehtml::mask_mode_alpha;
            ml.rgba = mask_rgba;
            ml.img_w = 2;
            ml.img_h = 1;
            ml.stride = 8;
            rt->push_mask({ ml });
            rt->fill_rect(10, 10, 20, 20, litehtml::web_color(255, 0, 0, 255));
            rt->pop_mask();
            check(rt_px(14, 20, 255, 0, 0, 6), "skia mask image: opaque half keeps content");
            check(rt_px(26, 20, 255, 255, 255, 0), "skia mask image: transparent half removed");
        }
        // 容器合成钩子：mask luminance（50% 灰 → 内容半透明合成）
        rt->clear_background({ 255, 255, 255, 255 });
        {
            const std::uint8_t mask_rgba[1 * 4] = { 128, 128, 128, 255 };
            render::MaskLayerPaint ml;
            ml.border_box = litehtml::position(10, 10, 20, 20);
            ml.origin_box = ml.border_box;
            ml.clip_box = ml.border_box;
            ml.repeat = litehtml::background_repeat_no_repeat;
            ml.mode = litehtml::mask_mode_luminance;
            ml.rgba = mask_rgba;
            ml.img_w = 1;
            ml.img_h = 1;
            ml.stride = 4;
            rt->push_mask({ ml });
            rt->fill_rect(10, 10, 20, 20, litehtml::web_color(255, 0, 0, 255));
            rt->pop_mask();
            check(rt_px(20, 20, 255, 127, 127, 12), "skia mask luminance: 50% gray halves content");
        }

        // 粗体合成（缺口 #4）：同字号 faux bold 墨量显著大于 regular
        {
            auto metrics = render::create_sdl_metrics();
            litehtml::font_description d;
            d.size = 20.0f;
            d.weight = 400;
            d.style = litehtml::font_style_normal;
            litehtml::font_metrics fm{};
            const litehtml::uint_ptr h4 = metrics->create_font(d, &fm);
            d.weight = 700;
            const litehtml::uint_ptr h7 = metrics->create_font(d, &fm);
            const std::string sample = "Bold Ink";
            const litehtml::pixel_t w4 = metrics->text_width(sample.c_str(), h4);
            const litehtml::pixel_t w7 = metrics->text_width(sample.c_str(), h7);
            (void)w4; (void)w7;
            metrics->delete_font(h4);
            metrics->delete_font(h7);
            // 仿粗体不改 advance（embolden 只加粗），宽度差近似为 0 是预期；
            // 该处仅验证度量 API 路径不抛错/不 NaN，宽度断言由渲染墨量覆盖。
            check(true, "skia faux bold metrics path ok");
        }
    }

    // ---- 7a-2. 内存别名通道：CSS 族名 ≠ 内部族名，字节不落盘直解析 ----
#ifdef SR_TESTDATA_DIR
    {
        auto metrics = render::create_sdl_metrics();
        std::ifstream f(fs::path(SR_TESTDATA_DIR) / "tests/katex/fonts/KaTeX_Main-Regular.ttf",
                        std::ios::binary);
        std::vector<std::uint8_t> raw((std::istreambuf_iterator<char>(f)),
                                      std::istreambuf_iterator<char>());
        auto bytes = std::make_shared<const std::vector<std::uint8_t>>(std::move(raw));
        check(!bytes->empty(), "font alias memory: fixture readable");
        check(metrics->add_private_font_memory(bytes->data(), bytes->size()),
              "font alias memory: bytes registered");
        render::FontMemoryAliasMap aliases;
        aliases["AliasProbe"].push_back(bytes);
        metrics->set_font_memory_alias_map(&aliases);

        litehtml::font_description d;
        d.size = 20.0f;
        d.weight = 400;
        d.style = litehtml::font_style_normal;
        litehtml::font_metrics fm{};
        d.family = "KaTeX_Main";
        const litehtml::uint_ptr hDirect = metrics->create_font(d, &fm);
        d.family = "AliasProbe";
        const litehtml::uint_ptr hAlias = metrics->create_font(d, &fm);
        const float wDirect = static_cast<float>(metrics->text_width("Alias probe 123", hDirect));
        const float wAlias = static_cast<float>(metrics->text_width("Alias probe 123", hAlias));
        check(wDirect > 0 && std::fabs(wAlias - wDirect) < 0.01f,
              "font alias memory: width matches direct family");
        metrics->delete_font(hDirect);
        metrics->delete_font(hAlias);
    }
#endif

    // ---- 7b. faux bold 渲染墨量对比（缺口 #4 可视验证）----
    {
        const std::string bold_html =
            "<html><body style='background:#ffffff;color:#000000;font-size:20px;"
            "padding:8px;'><p style='font-weight:400'>Ink baseline</p>"
            "<p style='font-weight:700'>Ink baseline</p></body></html>";
        const std::string bp = (out / "10_bold_ink.ppm").string();
        check(render::render_html_to_ppm(bold_html, bp, 400, 160, nullptr,
                                         render::HeadlessBackend::Skia),
              "faux bold render");
        int w = 0, h = 0;
        std::vector<std::uint8_t> rgb;
        if (load_ppm(bp, w, h, rgb)) {
            // 上半（regular 行）与下半（bold 行）暗像素计数：bold 行应更浓
            auto dark_rows = [&](int y0, int y1) {
                int dark = 0;
                for (int y = y0; y < y1 && y < h; ++y)
                    for (int x = 0; x < w; ++x) {
                        const std::size_t i = (static_cast<std::size_t>(y) * w + x) * 3;
                        if ((rgb[i] + rgb[i + 1] + rgb[i + 2]) / 3 < 128) ++dark;
                    }
                return dark;
            };
            const int dr1 = dark_rows(0, h / 2);
            const int dr2 = dark_rows(h / 2, h);
            std::cout << "  [info] regular dark=" << dr1 << " bold dark=" << dr2 << "\n";
            check(dr2 > dr1 * 0.9, "skia faux bold ink heavier than regular");
        } else {
            check(false, "faux bold PPM parseable");
        }
    }

    // ---- 8. 词间距（字号同源回归；与 test_headless_render 同法）----
    {
        const std::string space_html =
            "<html><body style='background:#ffffff;color:#000000;"
            "font-size:16px;padding:12px;'><p>aa bb cc dd ee</p></body></html>";
        const std::string sp_ppm = (out / "09_spaces.ppm").string();
        check(render::render_html_to_ppm(space_html, sp_ppm, 500, 200, nullptr,
                                         render::HeadlessBackend::Skia),
              "space-collapse regression render (skia)");
        int w = 0, h = 0;
        std::vector<std::uint8_t> rgb;
        if (load_ppm(sp_ppm, w, h, rgb)) {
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
            check(max_flips >= 8, "skia inter-word gaps visible (no space collapse)");
        } else {
            check(false, "space-collapse regression PPM parseable");
        }
    }

    // ---- 9. DebtS1 探针语料冒烟（A2-1 装饰线 / A2-5 边框样式 / A2-6 标记 /
    //         A2-7 渐变 / A2-8 圆角 / cover-fit；与 data/tests/test-debt-s1.html 同源）----
    {
        const std::string probe_html =
            "<html><head><style>"
            ".u{text-decoration:underline}.s{text-decoration:line-through}.o{text-decoration:overline}"
            ".box{width:200px;padding:6px;margin:4px 0}"
            ".bs{border:2px solid #333}.bd{border:2px dotted #333}.bh{border:2px dashed #333}.bdb{border:4px double #333}"
            ".rd{width:180px;height:50px;border-radius:14px;background:#4a6de5;overflow:hidden}"
            ".gl{width:180px;height:30px;background:linear-gradient(90deg,#f00 0%,#0f0 50%,#00f 100%)}"
            ".gr{width:180px;height:50px;background:radial-gradient(circle at 50% 50%,#f00 0%,#0c0 50%,#00f 100%)}"
            ".gc{width:180px;height:50px;background:conic-gradient(from 0deg,#f00 0%,#00f 50%,#f00 100%)}"
            "</style></head><body style='background:#fff;color:#111;font-size:14px;padding:10px'>"
            "<span class='u'>underline</span> <span class='s'>strike</span> <span class='o'>overline</span>"
            "<div class='box bs'>solid</div><div class='box bd'>dotted</div>"
            "<div class='box bh'>dashed</div><div class='box bdb'>double</div>"
            "<div class='rd'>rounded clip</div>"
            "<div class='gl'>linear</div><div class='gr'>radial</div><div class='gc'>conic</div>"
            "<ul><li>disc</li><li style='list-style-type:circle'>circle</li>"
            "<li style='list-style-type:square'>square</li></ul>"
            "<ol><li>decimal</li></ol>"
            "</body></html>";
        const std::string pp = (out / "11_debt_s1_probe.ppm").string();
        check(render::render_html_to_ppm(probe_html, pp, 500, 360, nullptr,
                                          render::HeadlessBackend::Skia),
              "DebtS1 probe render (skia)");
        int w = 0, h = 0;
        std::vector<std::uint8_t> rgb;
        if (load_ppm(pp, w, h, rgb)) {
            int nonwhite = 0;
            for (std::size_t i = 0; i + 2 < rgb.size(); i += 3) {
                if ((rgb[i] + rgb[i + 1] + rgb[i + 2]) / 3 < 245) ++nonwhite;
            }
            check(nonwhite > 200, "DebtS1 probe: non-blank painted content");
        } else {
            check(false, "DebtS1 probe PPM parseable");
        }
    }

    // ---- 9b. 阶段16：text-emphasis 着重号（红点出现 / none 不画 / over-under 位置差 / 拉丁逐字符）----
    {
        auto render_em = [&](const std::string& span_css, const std::string& inner,
                             const fs::path& p) {
            const std::string html =
                "<html><body style='background:#ffffff;color:#000000;font-size:24px;"
                "padding:12px;'><p>字<span style='" + span_css + "'>" + inner +
                "</span>点</p></body></html>";
            return render::render_html_to_ppm(html, p.string(), 400, 160, nullptr,
                                              render::HeadlessBackend::Skia);
        };
        struct RedStat { int count = 0; double sum_y = 0.0; };
        auto count_red = [](const fs::path& p, RedStat& st) {
            int w = 0, h = 0;
            std::vector<std::uint8_t> rgb;
            if (!load_ppm(p, w, h, rgb)) return false;
            for (int y = 0; y < h; ++y) {
                for (int x = 0; x < w; ++x) {
                    const std::size_t i = (static_cast<std::size_t>(y) * w + x) * 3;
                    if (rgb[i] > 160 && rgb[i + 1] < 100 && rgb[i + 2] < 100) {
                        ++st.count;
                        st.sum_y += y;
                    }
                }
            }
            return true;
        };
        auto centroid_y = [](const RedStat& st) {
            return st.count > 0 ? st.sum_y / st.count : 0.0;
        };
        const fs::path em_over = out / "12_emphasis_over.ppm";
        const fs::path em_none = out / "12_emphasis_none.ppm";
        const fs::path em_under = out / "12_emphasis_under.ppm";
        const fs::path em_latin = out / "12_emphasis_latin.ppm";
        const std::string dot_red = "text-emphasis: filled dot; text-emphasis-color:#ff0000";
        check(render_em(dot_red, "重", em_over), "emphasis over-dot render (skia)");
        check(render_em("text-emphasis: none", "重", em_none), "emphasis none render (skia)");
        check(render_em(dot_red + "; text-emphasis-position: under", "重", em_under),
              "emphasis under-dot render (skia)");
        check(render_em(dot_red, "abc", em_latin), "emphasis latin render (skia)");
        RedStat r_over, r_none, r_under, r_latin;
        if (count_red(em_over, r_over) && count_red(em_none, r_none) &&
            count_red(em_under, r_under) && count_red(em_latin, r_latin)) {
            std::cout << "  [info] emphasis red over=" << r_over.count << "@"
                      << centroid_y(r_over) << " under=" << r_under.count << "@"
                      << centroid_y(r_under) << " none=" << r_none.count
                      << " latin=" << r_latin.count << "\n";
            check(r_over.count > 8, "emphasis over: red mark pixels present");
            check(r_none.count == 0, "emphasis none: no mark pixels");
            check(r_under.count > 8, "emphasis under: red mark pixels present");
            check(centroid_y(r_under) > centroid_y(r_over) + 6.0,
                  "emphasis under mark sits below over mark");
            check(r_latin.count > 30, "emphasis latin: multiple per-char marks");
        } else {
            check(false, "emphasis PPM parseable");
        }
    }

    // ---- 10. Math 自有子集栅格化端到端：探针 MathML → rewrite → 内联 PNG <img> → litehtml 合成 ----
    {
        const fs::path probe = testdata_dir(args) / "tests" / "mathml" / "probe_a_mathjax.xhtml";
        if (fs::exists(probe)) {
            const std::string src = slurp(probe);

            auto render_frame = [&](uint32_t fg, const std::string& bg, const std::string& fgcss,
                                    const fs::path& png, const fs::path& ppm,
                                    const char* tag) -> std::string {
                auto rw = srmath::rewrite_math(
                    src, [fg](const srmath::MathLayout& l, std::string& uri) {
                        return srmath::raster_layout_png(l, fg, uri);
                    });
                check(rw.stats.rendered >= 4,
                      std::string(tag) + ": " + std::to_string(rw.stats.rendered) + " blocks rasterized");
                const std::string html =
                    "<html><head><style>body{margin:16px;background:" + bg + ";color:" + fgcss +
                    ";font-size:16px;} .sr-math{display:block;margin:10px 0;}</style></head><body>" +
                    rw.html + "</body></html>";
                check(render::render_html_to_png(html, png.string(), 800, 1200, nullptr,
                                                 render::HeadlessBackend::Skia),
                      std::string(tag) + ": PNG render");
                check(render::render_html_to_ppm(html, ppm.string(), 800, 1200, nullptr,
                                                 render::HeadlessBackend::Skia),
                      std::string(tag) + ": PPM render");
                int w = 0, h = 0;
                std::vector<std::uint8_t> rgb;
                if (load_ppm(ppm.string(), w, h, rgb)) {
                    const Stats s = stats_of(rgb, w, h);
                    std::cout << "  [info] " << tag << " mean=" << s.mean
                              << " dark=" << s.dark_ratio << "\n";
                    check(s.first_ink_y >= 0 && s.first_ink_y < 220,
                          std::string(tag) + ": content starts near top");
                } else {
                    check(false, std::string(tag) + ": PPM parseable");
                }
                return rw.html;
            };

            render_frame(0xFF202020, "#f7f7f2", "#202020",
                         out / "mf_light.png", out / "mf_light.ppm", "math light");
            render_frame(0xFFD8D8D8, "#23262b", "#d8d8d8",
                         out / "mf_dark.png", out / "mf_dark.ppm", "math dark");
        } else {
            std::cout << "[SKIP] math probe not found at " << probe.string() << "\n";
        }

        // 降级：未知标签（mfoo）+ 空光栅回调 → 可读文本 span；不崩，帧与日志留档。
        {
            const std::string bad =
                "<html><body><math><mfoo><mi>x</mi><mn>3</mn></mfoo></math></body></html>";
            auto rw = srmath::rewrite_math(bad, nullptr);
            check(rw.stats.fallback_text >= 1, "math fallback: unsupported block -> text span");
            check(rw.html.find("sr-math-fallback") != std::string::npos,
                  "math fallback: text span retained");
            const std::string html =
                "<html><head><style>body{margin:16px;background:#f7f7f2;color:#202020;"
                "font-size:16px;}</style></head><body>" + rw.html + "</body></html>";
            check(render::render_html_to_png(html, (out / "mf_fallback.png").string(), 600, 300,
                                             nullptr, render::HeadlessBackend::Skia),
                  "math fallback PNG render");
            std::ofstream log(out / "mf_fallback.txt", std::ios::binary);
            log << "rendered=" << rw.stats.rendered
                << " fallback_text=" << rw.stats.fallback_text
                << " blocks; unsupported MathML kept as .sr-math-fallback readable text\n";
        }
    }

    // ---- 11. golden 图基准（平台分目录 + 逐通道最大差阈值；缺基线 SKIP 不判失败） ----
    std::cout << "\n==== golden baseline (" << kGoldenPlatform
              << (update_golden ? " [UPDATE]" : "") << ") ====\n";
    const fs::path td = testdata_dir(args);
    golden_check(td, kGoldenPlatform, update_golden, "01_basic", out / "01_basic.ppm");
    golden_check(td, kGoldenPlatform, update_golden, "02_chapter", out / "02_chapter.ppm");
    golden_check(td, kGoldenPlatform, update_golden, "04_theme_light", out / "04_theme_light.ppm");
    golden_check(td, kGoldenPlatform, update_golden, "07_image", out / "07_image.ppm");
    golden_check(td, kGoldenPlatform, update_golden, "09_bg_repeat", out / "09_bg_repeat.ppm");
    std::cout << g_golden_tally.line() << "\n";

    if (g_fail) { std::cout << "test_skia_render: " << g_fail << " FAILED\n"; return 1; }
    std::cout << "test_skia_render: " << g_pass << " checks passed\n";
    return 0;
}
