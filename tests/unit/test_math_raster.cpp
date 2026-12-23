// Math 批：自有子集栅格化回归
//   1) 分数 / 根号 / 上下标 / 矩阵四类图元出图非空（Skia PNG data URI）
//   2) 超子集标签降级为可读文本并计数；非法 / 空输入不崩
//   3) rewrite_math 经光栅回调注入 <img>，不可用回退 <span> 文本
#include "../Engine/DataUri.h"
#include "../Engine/MathLayout.h"
#include "../Engine/MathRaster.h"
#include "../support/golden_diff.h"

#include <stb_image.h>   // 解码实现在 Engine/stb_image_impl.cpp（core 链接）

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>
#include "TempDir.h"

namespace fs = std::filesystem;

// 语料里被 Content MathML 降级口径计为 unsupported 的块数（2026-12-22 实测钉死，
// 见文件末尾语料断言的说明；改口径必须同批改这个常数）。
static constexpr int EXPECTED_CONTENT_UNSUPPORTED = 11;   // 逐块清单见 .build/mathml/mathfallback_out/corpus_unsupported.txt

static int g_fail = 0;
static golden::Tally g_golden_tally; // golden 三态汇总（集成线写进批次报告）
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

// 带消息的失败：CHECK 只接条件表达式，字符串消息走这个宏。
static void fail_msg(int line, const char* file, const std::string& msg) {
    std::cout << "FAIL " << file << ":" << line << ": " << msg << std::endl;
    ++g_fail;
}
#define FAIL_MSG(msg) fail_msg(__LINE__, __FILE__, (msg))

static int count_of(const std::string& hay, const std::string& needle) {
    int n = 0; size_t pos = 0;
    while ((pos = hay.find(needle, pos)) != std::string::npos) { ++n; pos += needle.size(); }
    return n;
}

static bool has_radical(const srmath::MathLayout& l) {
    for (const auto& op : l.ops) if (op.kind == srmath::OpKind::Radical) return true;
    return false;
}

// ---- MathML golden 基准（data/golden-math/<platform>/，--update-golden 刷新） ----
// 锁的是「MathML → 图元 → 栅格」这一段：固定 fs=18、无真实字体度量、逐通道容差 0。
// 行内基线/行高/行撑高属于文档层，由 test_mathml_pages 的数值断言守，不进这里。
#if defined(_WIN32)
constexpr const char* kMathGoldenPlatform = "win-x64";
#elif defined(__linux__)
constexpr const char* kMathGoldenPlatform = "linux-x64";
#else
constexpr const char* kMathGoldenPlatform = "unknown";
#endif

static fs::path math_testdata() {
#if defined(SR_TESTDATA_DIR)
    return fs::path(SR_TESTDATA_DIR);
#else
    return fs::current_path() / "data";
#endif
}

static bool load_ppm(const fs::path& p, int& w, int& h, std::vector<std::uint8_t>& rgb) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    std::string magic;
    f >> magic;
    if (magic != "P6") return false;
    int maxv = 0;
    f >> w >> h >> maxv;
    if (w <= 0 || h <= 0 || maxv != 255) return false;
    // 头部结束符只吞一个空白字符；Windows 检出的基线可能带 CRLF，多吞一个 '\n'
    // 会把首像素错位 1 字节。
    int sep = f.get();
    if (sep == '\r' && f.peek() == '\n') f.get();
    rgb.resize(static_cast<std::size_t>(w) * h * 3);
    f.read(reinterpret_cast<char*>(rgb.data()), static_cast<std::streamsize>(rgb.size()));
    return static_cast<std::size_t>(f.gcount()) == rgb.size();
}

// MathLayout → 白底 PPM：先栅格成 PNG data URI，解码后按 alpha 合到白底再丢 alpha
// （P6 只有 RGB，透明底的 RGB 值不可依赖）。
static bool write_math_ppm(const srmath::MathLayout& l, const fs::path& out, int& w, int& h) {
    std::string uri;
    if (!srmath::raster_layout_png(l, 0xFF202020u, uri)) return false;
    std::vector<std::uint8_t> png;
    if (!srmath::decode_data_uri(uri, png)) return false;
    int channels = 0;
    unsigned char* px = stbi_load_from_memory(png.data(), static_cast<int>(png.size()),
                                              &w, &h, &channels, 4);
    if (!px) return false;
    std::vector<std::uint8_t> rgb(static_cast<std::size_t>(w) * h * 3);
    for (std::size_t i = 0, n = static_cast<std::size_t>(w) * h; i < n; ++i) {
        const unsigned a = px[i * 4 + 3];
        for (int c = 0; c < 3; ++c) {
            const unsigned v = px[i * 4 + c];
            rgb[i * 3 + c] =
                static_cast<std::uint8_t>((v * a + 255u * (255u - a) + 127u) / 255u);
        }
    }
    stbi_image_free(px);
    std::error_code ec;
    fs::create_directories(out.parent_path(), ec);
    std::ofstream f(out, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f << "P6\n" << w << " " << h << "\n255\n";
    f.write(reinterpret_cast<const char*>(rgb.data()), static_cast<std::streamsize>(rgb.size()));
    return static_cast<bool>(f);
}

// 判据见 tests/support/golden_diff.h（SIMP-27 起两层判定）：同一份图元 + 同一 STIX
// bundle + 同一 FreeType，输出应几乎逐字节相同；判据容忍 ≤2 级色差与 1px 取整，
// 位移 ≥2px / 图元错位或缺失 / 行数变化一律判红。
static void math_golden_check(bool update, const std::string& name, const srmath::MathLayout& l) {
    const fs::path ref = math_testdata() / "golden-math" / kMathGoldenPlatform / (name + ".ppm");
    const fs::path scratch = sr_test::temp_root("math_raster") / ("sr_math_golden_" + name + ".ppm");
    int w = 0, h = 0;
    if (!write_math_ppm(l, scratch, w, h)) { FAIL_MSG("math golden raster " + name); return; }
    std::error_code rmec;
    if (update) {
        std::error_code ec;
        fs::create_directories(ref.parent_path(), ec);
        std::error_code cpec;
        fs::copy_file(scratch, ref, fs::copy_options::overwrite_existing, cpec);
        std::printf("[golden-update] %s %dx%d -> %s\n", name.c_str(), w, h, ref.string().c_str());
        fs::remove(scratch, rmec);
        CHECK(!cpec);
        return;
    }
    int rw = 0, rh = 0;
    std::vector<std::uint8_t> cur, base;
    if (!load_ppm(scratch, rw, rh, cur) || rw != w || rh != h) {
        FAIL_MSG("math golden readback " + name);
        return;
    }
    fs::remove(scratch, rmec);
    if (!fs::exists(ref)) {
        // 缺基线算失败：SKIP 会让样本永久「看起来是绿的」。
        std::printf("[GOLDEN-MISSING] golden-math %s: 无 %s（--update-golden 生成）\n",
                    name.c_str(), ref.string().c_str());
        FAIL_MSG("math golden 缺基线 " + name);
        return;
    }
    if (!load_ppm(ref, rw, rh, base)) { FAIL_MSG("math golden parse " + name); return; }
    if (rw != w || rh != h) {
        FAIL_MSG("math golden dims " + name + " size=" + std::to_string(w) + "x" +
               std::to_string(h) + "/" + std::to_string(rw) + "x" + std::to_string(rh));
        return;
    }
    // SIMP-27：判据换成两层（感知哈希 + 结构指纹），参数与其他 golden 同源
    // （tests/golden/criteria.ini）。数学样张仍是同一份图元 + 同一 STIX bundle，
    // 期望几乎逐字节相同；判据放宽的只有 ≤2 级色差与 1px 取整，位移 ≥2px、
    // 图元错位/缺失、整块错位依旧判红。
    golden::Image left, right;
    left.width = w;
    left.height = h;
    left.rgb = base;
    right.width = w;
    right.height = h;
    right.rgb = cur;
    const golden::CriteriaLoad load = golden::load_criteria(golden::criteria_path());
    for (const std::string& warning : load.warnings)
        std::printf("[GOLDEN-WARN] %s\n", warning.c_str());
    const golden::Report report = golden::compare(left, right, load.criteria);
    g_golden_tally.record(report);
    std::printf("%s", golden::format_text("golden-math/" + name + ".ppm", name + ".ppm",
                                          report, load.criteria).c_str());
    // 版式不变式（0 容差）：像素层放过抗锯齿，但版式字段一个都不许动。
    const golden::LayoutDiff layout_diff = golden::compare_layout(
        golden::layout_fingerprint(left, load.criteria, name),
        golden::layout_fingerprint(right, load.criteria, name), load.criteria);
    for (const std::string& reason : layout_diff.reasons)
        std::printf("[LAYOUT-DIFF] golden-math %s：%s\n", name.c_str(), reason.c_str());
    if (!layout_diff.equal) FAIL_MSG("math golden 版式不变式 " + name);
    {
        golden::LayoutDiff json_diff;
        std::string json_error;
        if (!golden::compare_against_json_file(std::string(SR_GOLDEN_LAYOUT_DIR) + "/" + name + ".json",
                                               right, load.criteria, json_diff, json_error)) {
            std::printf("[JSON-BASELINE] golden-math %s：%s\n", name.c_str(), json_error.c_str());
            FAIL_MSG("math golden JSON 基线 " + name);
        } else {
            for (const std::string& reason : json_diff.reasons)
                std::printf("[JSON-BASELINE] golden-math %s：%s\n", name.c_str(), reason.c_str());
            if (!json_diff.equal) FAIL_MSG("math golden JSON 基线不一致 " + name);
        }
    }
    if (report.verdict.failed(load.criteria)) FAIL_MSG("math golden 判定=" + std::string(report.verdict.label()) + " " + name);
    else std::printf("[golden] %s 判定=%s (%dx%d)\n", name.c_str(), report.verdict.label(), w, h);
}

// golden 尺寸口径（SIMP-52，2026-12-24 重录 sqrt/script 时补）：
//   打印出来的 dims = 布局尺寸 × 2（MathRaster.cpp: W=(layout.width+2*kRasterPad)*kSS，
//   kRasterPad=6、kSS=2），报错行 `size=<当前>/<golden>` 的前半才是当前值。
//   本组用例以 t_metrics=nullptr 调 layout_mathml ⇒ 墨迹回调不执行，SdlFont 的墨迹口径
//   改动影响不到这些 golden；重录原因是批 2 的数学常量：
//   rw=lround(0.928·fs)（旧 max(18,fs+6)）、根号 dy=t+gapInk（间隙 0.085/0.170em）、
//   SpaceAfterScript=lround(0.04·fs)。详见 data/golden-math/<platform>/WHY.md。
// 六个固定用例（参数固定，跨机器可复现）；limits 取行间公式才有上下限与 1.35× 放大。
static void run_math_goldens(bool update) {
    struct Case { const char* name; const char* mathml; bool display; };
    const Case cases[] = {
        {"frac", "<mfrac><mrow><mi>a</mi><mo>+</mo><mi>b</mi></mrow><mi>c</mi></mfrac>", false},
        {"sqrt", "<msqrt><mrow><msup><mi>x</mi><mn>2</mn></msup><mo>+</mo>"
                 "<msup><mi>y</mi><mn>2</mn></msup></mrow></msqrt>", false},
        {"script", "<msubsup><mi>x</mi><mi>i</mi><mn>2</mn></msubsup>", false},
        {"table", "<mtable><mtr><mtd><mn>1</mn></mtd><mtd><mn>2</mn></mtd></mtr>"
                  "<mtr><mtd><mn>3</mn></mtd><mtd><mn>4</mn></mtd></mtr></mtable>", false},
        {"limits", "<munderover><mo>&#x2211;</mo><mrow><mi>i</mi><mo>=</mo><mn>1</mn></mrow>"
                   "<mi>n</mi></munderover>", true},
        {"enclose", "<menclose notation=\"box\"><mi>x</mi></menclose>", false},
    };
    std::printf("\n==== golden-math baseline (%s)%s ====\n",
                kMathGoldenPlatform, update ? " [update]" : "");
    for (const auto& c : cases) {
        auto l = srmath::layout_mathml(c.mathml, nullptr, 18, c.display);
        CHECK(l.ok);
        if (!l.ok) continue;
        math_golden_check(update, c.name, l);
    }
}

int main(int argc, char** argv) {
    bool update_golden = false;
    for (int i = 1; i < argc; ++i)
        if (std::string(argv[i]) == "--update-golden") update_golden = true;
    const uint32_t fg = 0xFF1A1A1A;

    // 1) 分式：排版 + 光栅化 PNG 非空
    {
        const std::string m =
            "<mfrac><mrow><mi>a</mi><mo>+</mo><mi>b</mi></mrow><mi>c</mi></mfrac>";
        auto l = srmath::layout_mathml(m);
        CHECK(l.ok);
        CHECK(!l.ops.empty());
        std::string uri;
        CHECK(srmath::raster_layout_png(l, fg, uri));
        CHECK(uri.rfind("data:image/png;base64,", 0) == 0);
        CHECK(uri.size() > 40);
    }

    // 2) 根号：含 Radical 图元
    {
        const std::string m =
            "<msqrt><mrow><msup><mi>x</mi><mn>2</mn></msup><mo>+</mo>"
            "<msup><mi>y</mi><mn>2</mn></msup></mrow></msqrt>";
        auto l = srmath::layout_mathml(m);
        CHECK(l.ok);
        CHECK(has_radical(l));
        std::string uri;
        CHECK(srmath::raster_layout_png(l, fg, uri));
        CHECK(uri.size() > 40);
    }

    // 3) 上下标（msubsup）
    {
        const std::string m = "<msubsup><mi>x</mi><mi>i</mi><mn>2</mn></msubsup>";
        auto l = srmath::layout_mathml(m);
        CHECK(l.ok);
        CHECK(l.ops.size() >= 3);
        std::string uri;
        CHECK(srmath::raster_layout_png(l, fg, uri));
        CHECK(uri.size() > 40);
    }

    // 4) 矩阵 3×3：至少 9 个文本图元
    {
        const std::string m =
            "<mtable>"
            "<mtr><mtd><mn>1</mn></mtd><mtd><mn>2</mn></mtd><mtd><mn>3</mn></mtd></mtr>"
            "<mtr><mtd><mn>4</mn></mtd><mtd><mn>5</mn></mtd><mtd><mn>6</mn></mtd></mtr>"
            "<mtr><mtd><mn>7</mn></mtd><mtd><mn>8</mn></mtd><mtd><mn>9</mn></mtd></mtr>"
            "</mtable>";
        auto l = srmath::layout_mathml(m);
        CHECK(l.ok);
        int texts = 0;
        for (const auto& op : l.ops) if (op.kind == srmath::OpKind::Text) ++texts;
        CHECK(texts >= 9);
        std::string uri;
        CHECK(srmath::raster_layout_png(l, fg, uri));
        CHECK(uri.size() > 40);
    }

    // 5) 超子集未知标签：降级计数，alt 非空；空 / 非法不崩；mroot 已支持
    {
        const std::string m = "<math><mfoo><mi>x</mi></mfoo></math>";
        auto l = srmath::layout_mathml(m);
        CHECK(l.unsupported >= 1);
        CHECK(!l.alt.empty());

        auto root = srmath::layout_mathml("<mroot><mi>x</mi><mn>3</mn></mroot>");
        CHECK(root.ok);
        CHECK(root.unsupported == 0);
        CHECK(has_radical(root));

        auto empty = srmath::layout_mathml("");
        CHECK(!empty.ok);
        auto bogus = srmath::layout_mathml("<math><bogus a=\"1\"></bogus></math>");
        CHECK(bogus.unsupported >= 1);  // 未知标签计数；空元素无文本不崩即可
    }

    // 5c) 选择/复制的文本口径：alt = 子树文本拼接（等同浏览器 textContent），
    //     字符级选择把公式当原子项，复制内容即 alt。
    {
        auto frac = srmath::layout_mathml("<math><mfrac><mn>1</mn><mn>2</mn></mfrac></math>");
        CHECK(frac.ok && frac.alt == "12");

        auto root = srmath::layout_mathml(
            "<math><msqrt><mi>x</mi><mo>+</mo><mn>1</mn></msqrt></math>");
        CHECK(root.ok && root.alt == "x+1");
    }

    // 5b) 属性与新增元素：script 缩放 / mathvariant / mspace / mfenced / mover /
    //     mphantom / menclose / mmultiscripts / semantics
    {
        auto sup = srmath::layout_mathml("<msup><mi>x</mi><mn>2</mn></msup>");
        CHECK(sup.ok);
        int mainSize = 0, scriptSize = 0;
        for (const auto& op : sup.ops) {
            if (op.text == "x") mainSize = op.size;
            if (op.text == "2") scriptSize = op.size;
        }
        CHECK(mainSize > 0 && scriptSize > 0 && scriptSize < mainSize);

        auto bold = srmath::layout_mathml("<mi mathvariant=\"bold\">y</mi>");
        CHECK(bold.ok);
        bool sawBold = false;
        for (const auto& op : bold.ops) if (op.text == "y") sawBold = op.bold;
        CHECK(sawBold);
        auto italic = srmath::layout_mathml("<mi>x</mi>");
        bool sawItalic = false;
        for (const auto& op : italic.ops) if (op.text == "x") sawItalic = op.italic;
        CHECK(sawItalic);   // 单字符变量默认斜体

        auto space = srmath::layout_mathml("<mrow><mi>a</mi><mspace width=\"2em\"/><mi>b</mi></mrow>");
        CHECK(space.ok);
        auto narrow = srmath::layout_mathml("<mrow><mi>a</mi><mi>b</mi></mrow>");
        CHECK(space.width > narrow.width);

        auto fenced = srmath::layout_mathml("<mfenced open=\"[\" close=\"]\" separators=\";\">"
                                            "<mi>a</mi><mi>b</mi></mfenced>");
        CHECK(fenced.ok);
        CHECK(fenced.ops.size() >= 4);   // [ a ; b ]

        auto mover = srmath::layout_mathml("<mover><mi>x</mi><mo>^</mo></mover>");
        CHECK(mover.ok);
        auto munder = srmath::layout_mathml("<munder><mo>∑</mo><mi>i</mi></munder>");
        CHECK(munder.ok);

        auto phantom = srmath::layout_mathml("<mphantom><mi>x</mi></mphantom>");
        CHECK(phantom.ok);
        CHECK(phantom.width > 0 && phantom.height > 0);
        int phantomTexts = 0;
        for (const auto& op : phantom.ops) if (op.kind == srmath::OpKind::Text) ++phantomTexts;
        CHECK(phantomTexts == 0);   // 占位不可见

        auto enclosed = srmath::layout_mathml("<menclose notation=\"box\"><mi>x</mi></menclose>");
        CHECK(enclosed.ok);
        int lines = 0;
        for (const auto& op : enclosed.ops) if (op.kind == srmath::OpKind::HLine) ++lines;
        CHECK(lines == 4);   // 矩形四条边

        auto multi = srmath::layout_mathml(
            "<mmultiscripts><mi>T</mi><mi>i</mi><mn>2</mn>"
            "<mprescripts/><mi>j</mi><mn>3</mn></mmultiscripts>");
        CHECK(multi.ok);
        int multiTexts = 0;
        for (const auto& op : multi.ops) if (op.kind == srmath::OpKind::Text) ++multiTexts;
        CHECK(multiTexts >= 5);

        auto sem = srmath::layout_mathml(
            "<semantics><mi>x</mi><annotation encoding=\"TeX\">x</annotation></semantics>");
        CHECK(sem.ok);
        CHECK(sem.unsupported == 0);
        bool semX = false;
        for (const auto& op : sem.ops) if (op.text == "x") semX = true;
        CHECK(semX);

        // 分式分数线位于基线上方（数学轴）；上标/多脚本高度覆盖字形墨迹边界；
        // mstyle mathvariant 继承到子树；未知标签逐节点降级不丢其余结构。
        auto fracAxis = srmath::layout_mathml("<mfrac><mi>a</mi><mi>b</mi></mfrac>");
        CHECK(fracAxis.ok);
        int barY = -1;
        for (const auto& op : fracAxis.ops)
            if (op.kind == srmath::OpKind::HLine) barY = op.y1;
        CHECK(barY >= 0 && barY < fracAxis.baseline);
        CHECK(fracAxis.baseline - barY >= 2 && fracAxis.baseline - barY <= 6);

        auto supBox = srmath::layout_mathml("<msup><mi>x</mi><mn>2</mn></msup>");
        CHECK(supBox.ok);
        for (const auto& op : supBox.ops) {
            if (op.kind != srmath::OpKind::Text) continue;
            const int asc = op.size + std::max(2, op.size / 6);
            const int desc = std::max(1, std::max(4, op.size / 3) - std::max(2, op.size / 6));
            CHECK(op.y - asc >= 0);
            CHECK(op.y + desc <= supBox.height);
        }

        auto ms = srmath::layout_mathml(
            "<mmultiscripts><mi>T</mi><mi>i</mi><mn>2</mn></mmultiscripts>");
        CHECK(ms.ok);
        int baseY = -1, supY = -1;
        for (const auto& op : ms.ops) {
            if (op.text == "T") baseY = op.y;
            if (op.text == "2") supY = op.y;
        }
        CHECK(baseY > 0 && supY > 0 && supY < baseY);

        auto mv = srmath::layout_mathml(
            "<mstyle mathvariant=\"bold\"><mi>x</mi><mi>y</mi></mstyle>");
        CHECK(mv.ok);
        int boldCount = 0;
        for (const auto& op : mv.ops) if (op.kind == srmath::OpKind::Text && op.bold) ++boldCount;
        CHECK(boldCount == 2);

        auto degraded = srmath::layout_mathml(
            "<mrow><mi>a</mi><mfoo><mfrac><mi>1</mi><mi>2</mi></mfrac></mfoo><mi>b</mi></mrow>");
        CHECK(degraded.ok);
        CHECK(degraded.unsupported >= 1);
        int degradedBars = 0, degradedTexts = 0;
        for (const auto& op : degraded.ops) {
            if (op.kind == srmath::OpKind::HLine) ++degradedBars;
            if (op.kind == srmath::OpKind::Text) ++degradedTexts;
        }
        CHECK(degradedBars == 1);   // 未知外壳内的分式仍按结构排版
        CHECK(degradedTexts >= 4);
    }

    // 5c) 表格：columnspan/rowspan 与 columnalign 不崩且内容齐全
    {
        const std::string m =
            "<mtable columnalign=\"left right\">"
            "<mtr><mtd columnspan=\"2\"><mi>a</mi></mtd></mtr>"
            "<mtr><mtd rowspan=\"2\"><mi>b</mi></mtd><mtd><mi>c</mi></mtd></mtr>"
            "<mtr><mtd><mi>d</mi></mtd></mtr>"
            "</mtable>";
        auto l = srmath::layout_mathml(m);
        CHECK(l.ok);
        int texts = 0;
        for (const auto& op : l.ops) if (op.kind == srmath::OpKind::Text) ++texts;
        CHECK(texts >= 4);
        std::string uri;
        CHECK(srmath::raster_layout_png(l, fg, uri));
    }

    // 6) rewrite_math：可用回调注入 <img>；空回调回退文本 <span>
    {
        const std::string html =
            "<p>一 <math><mfrac><mi>a</mi><mi>b</mi></mfrac></math> 二</p>";

        auto ok_raster = [&](const srmath::MathLayout& l, std::string& out) {
            return srmath::raster_layout_png(l, fg, out);
        };
        auto r1 = srmath::rewrite_math(html, ok_raster);
        CHECK(r1.stats.mathml_blocks == 1);
        CHECK(r1.stats.rendered == 1);
        CHECK(count_of(r1.html, "<img class=\"sr-math\"") == 1);

        auto r2 = srmath::rewrite_math(html, nullptr);
        CHECK(r2.stats.fallback_text == 1);
        CHECK(count_of(r2.html, "sr-math-fallback") == 1);
    }

    // 6a) rewrite：img 逻辑宽高属性；display=block 块级包装；未知标签强制降级
    {
        auto ok_raster = [&](const srmath::MathLayout& l, std::string& out) {
            return srmath::raster_layout_png(l, fg, out);
        };
        auto r = srmath::rewrite_math("<math><mfrac><mi>a</mi><mi>b</mi></mfrac></math>",
                                      ok_raster);
        CHECK(r.stats.rendered == 1);
        CHECK(r.html.find("width=\"") != std::string::npos);
        CHECK(r.html.find("height=\"") != std::string::npos);
        CHECK(r.html.find("sr-math-block") == std::string::npos);   // 行内不包块

        auto rb = srmath::rewrite_math("<math display=\"block\"><mi>x</mi></math>", ok_raster);
        CHECK(rb.stats.rendered == 1);
        CHECK(rb.html.find("sr-math-block") != std::string::npos);

        auto ru = srmath::rewrite_math("<math><mfoo><mi>x</mi></mfoo></math>", ok_raster);
        CHECK(ru.stats.rendered == 0);
        CHECK(ru.stats.fallback_text == 1);
        CHECK(ru.html.find("sr-math-fallback") != std::string::npos);
    }

    // 6b) rewrite_math：首段前文保留，且整段 <math> 不残留外层标签
    {
        const std::string html =
            "<p>前文一段</p><h2>公式</h2>"
            "<math xmlns=\"http://www.w3.org/1998/Math/MathML\" display=\"block\">"
            "<mfrac><mi>a</mi><mi>b</mi></mfrac></math><p>后文一段</p>";
        auto r = srmath::rewrite_math(html, nullptr);
        CHECK(r.stats.mathml_blocks == 1);
        CHECK(r.html.find("前文一段") != std::string::npos);
        CHECK(r.html.find("后文一段") != std::string::npos);
        CHECK(r.html.find("公式") != std::string::npos);
        CHECK(count_of(r.html, "<math") == 0);
        CHECK(count_of(r.html, "</math>") == 0);
    }

    // 6c) TextMetrics 注入（原生 el_math 路径）：宽度/基线取真实度量
    {
        srmath::TextMetrics tm;
        tm.width = [](const std::string& t, int fs, bool, bool) {
            return static_cast<int>(t.size()) * fs;   // 每字符 = 1em
        };
        tm.ascent = [](int fs, bool, bool) { return fs; };
        tm.descent = [](int, bool, bool) { return 4; };

        auto est = srmath::layout_mathml("<mi>abc</mi>");
        auto real = srmath::layout_mathml("<mi>abc</mi>", &tm, 20);
        CHECK(est.ok && real.ok);
        CHECK(real.width >= 60);
        CHECK(real.width > est.width);
        CHECK(real.baseline == 20);
        CHECK(real.height == 24);

        bool sawBold = false, sawItalic = false;
        tm.width = [&](const std::string& t, int fs, bool b, bool i) {
            sawBold = sawBold || b;
            sawItalic = sawItalic || i;
            return static_cast<int>(t.size()) * fs;
        };
        auto styled = srmath::layout_mathml(
            "<mi mathvariant=\"bold-italic\">z</mi>", &tm, 18);
        CHECK(styled.ok);
        CHECK(sawBold && sawItalic);
    }

    // 7) rewrite_svg：可用回调注入 <img class="sr-svg">；空/失败回调保留原始内联标记
    {
        const std::string html =
            "<p>图一 <svg xmlns=\"http://www.w3.org/2000/svg\" width=\"40\" height=\"40\">"
            "<circle cx=\"20\" cy=\"20\" r=\"16\"/></svg> 尾</p>";

        auto ok_svg = [&](const std::string&, std::string& out) {
            out = "data:image/png;base64,AAA";
            return true;
        };
        auto r1 = srmath::rewrite_svg(html, ok_svg);
        CHECK(r1.stats.svg_blocks == 1);
        CHECK(r1.stats.rendered == 1);
        CHECK(count_of(r1.html, "<img class=\"sr-svg\"") == 1);
        CHECK(count_of(r1.html, "<svg") == 0);

        auto r2 = srmath::rewrite_svg(html, nullptr);
        CHECK(r2.stats.fallback == 1);
        CHECK(count_of(r2.html, "<svg") == 1);

        auto bad_svg = [&](const std::string&, std::string&) { return false; };
        auto r3 = srmath::rewrite_svg(html, bad_svg);
        CHECK(r3.stats.fallback == 1);
        CHECK(count_of(r3.html, "<svg") == 1);
    }

    // 8) raster_svg_png：真实 lunasvg 光栅内联 SVG → PNG data URI 非空；空/非法返回 false
    {
        const std::string svg =
            "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"64\" height=\"64\">"
            "<rect x=\"4\" y=\"4\" width=\"56\" height=\"56\" fill=\"#2a6\"/>"
            "<circle cx=\"32\" cy=\"32\" r=\"18\" fill=\"#fff\"/></svg>";
        std::string uri;
        CHECK(srmath::raster_svg_png(svg, uri));
        CHECK(uri.rfind("data:image/png;base64,", 0) == 0);
        CHECK(uri.size() > 40);

        std::string bad;
        CHECK(!srmath::raster_svg_png("<<<not svg>>>", bad));
        CHECK(!srmath::raster_svg_png("", bad));
    }

    // MathML3 初等数学：mstack 竖式加法（含 msline/msrow）
    {
        const std::string m =
            "<mstack><msrow><mn>1</mn><mn>2</mn><mn>3</mn></msrow>"
            "<msline/>"
            "<msrow><mn>4</mn><mn>5</mn><mn>6</mn></msrow>"
            "<msline/>"
            "<msrow><mn>5</mn><mn>7</mn><mn>9</mn></msrow></mstack>";
        auto l = srmath::layout_mathml(m);
        CHECK(l.ok);
        CHECK(l.unsupported == 0);
        CHECK(l.ops.size() >= 9);   // 9 数字 + 2 横线
        bool hasLine = false;
        for (const auto& op : l.ops) if (op.kind == srmath::OpKind::HLine) hasLine = true;
        CHECK(hasLine);
        std::string uri;
        CHECK(srmath::raster_layout_png(l, fg, uri));
        CHECK(uri.size() > 40);
    }

    // mlongdiv 长除
    {
        const std::string m =
            "<mlongdiv><mn>3</mn><mn>126</mn><mn>42</mn></mlongdiv>";
        auto l = srmath::layout_mathml(m);
        CHECK(l.ok);
        CHECK(l.unsupported == 0);
        CHECK(!l.ops.empty());
    }

    // mlabeledtr 带标签行（标签列降级，单元格正常）
    {
        const std::string m =
            "<mtable><mlabeledtr><mtd><mtext>(1)</mtext></mtd>"
            "<mtd><mi>x</mi></mtd><mtd><mo>=</mo></mtd><mtd><mn>1</mn></mtd>"
            "</mlabeledtr></mtable>";
        auto l = srmath::layout_mathml(m);
        CHECK(l.ok);
        CHECK(l.unsupported == 0);
    }

    // mscarries 进位行
    {
        const std::string m =
            "<mstack><mscarries><mscarry><mn>1</mn></mscarry><none/></mscarries>"
            "<msrow><mn>2</mn><mn>7</mn></msrow>"
            "<msrow><mn>3</mn><mn>5</mn></msrow><msline/>"
            "<msrow><mn>6</mn><mn>2</mn></msrow></mstack>";
        auto l = srmath::layout_mathml(m);
        CHECK(l.ok);
        CHECK(l.unsupported == 0);
    }

    // 语料驱动回归：W3C/Mozilla/MathML3 规范测试页 611 个 <math> 块全量排版，
    // 要求 unsupported==0（全部标签已支持）且 ok（产出可绘制内容）。
    // 语料清单 data/tests/mathml/corpus.json（由测试页提取，见 src/Tests 注释）。
    {
        const std::string corpusPath = std::string(SR_TESTDATA_DIR) + "/tests/mathml/corpus.json";
        std::ifstream cf(corpusPath, std::ios::binary);
        if (cf) {
            std::string json((std::istreambuf_iterator<char>(cf)), std::istreambuf_iterator<char>());
            // 极简 JSON 字符串数组提取：找 "math":"..." 值（转义 \" 与 \\）。
            // 语料判定的三件事（2026-12-22）：
            //  a. 逐块统计 unsupported / not-ok；
            //  b. 反向自证一：unsupported>0 ⟺「块里确有表外标签」（独立栈式扫描）；
            //  c. 反向自证二：把表外标签替换成表内运算符后 unsupported 必须归零。
            // 扫描器是**独立实现**（不调用引擎的 count_unsupported），否则校验就成了同义反复。
            int total = 0, bad = 0, notOk = 0;
            int premiseMismatch = 0;      // unsupported 与「是否有表外标签」不等价的块数
            int mappedVariantBad = 0;     // 表外标签替换成表内后仍 unsupported 的块数

            // 独立栈式扫描：跳过注释 / 处理指令 / DOCTYPE / 空名标签，
            // 整段跳过 annotation-xml、svg 子树（其内部是任意 XML）。
            auto unmapped_tags = [](const std::string& s) {
                std::vector<std::string> out;
                int skip = 0;
                for (size_t i = 0; i + 1 < s.size(); ++i) {
                    if (s[i] != '<') continue;
                    if (s.compare(i, 4, "<!--") == 0) {
                        const size_t e = s.find("-->", i + 4);
                        i = (e == std::string::npos) ? s.size() : e + 2;
                        continue;
                    }
                    if (s[i + 1] == '?' || s[i + 1] == '!') {   // <?xml …?> / <!DOCTYPE …>
                        const size_t e = s.find('>', i);
                        i = (e == std::string::npos) ? s.size() : e;
                        continue;
                    }
                    size_t j = i + 1;
                    const bool closing = (s[j] == '/');
                    if (closing) ++j;
                    const size_t b = j;
                    while (j < s.size() &&
                           (std::isalnum(static_cast<unsigned char>(s[j])) || s[j] == ':' ||
                            s[j] == '-' || s[j] == '_'))
                        ++j;
                    if (j == b) continue;   // 空名标签（<>、</>）：不是数学标签，别当表外
                    std::string tag = s.substr(b, j - b);
                    for (char& c : tag)
                        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                    const size_t colon = tag.rfind(':');
                    if (colon != std::string::npos) tag = tag.substr(colon + 1);
                    const size_t gt = s.find('>', j);
                    const bool selfclose = gt != std::string::npos && gt > 0 && s[gt - 1] == '/';
                    const bool foreign = (tag == "annotation-xml" || tag == "svg");
                    if (skip > 0) {
                        if (foreign) {
                            if (closing) --skip;
                            else if (!selfclose) ++skip;
                        }
                    } else if (foreign) {
                        if (!selfclose) skip = 1;
                    } else if (!closing && !srmath::content_tag_presentable(tag)) {
                        out.push_back(tag);
                    }
                    if (gt != std::string::npos) i = gt;
                }
                return out;
            };

            // 标签边界感知的替换：只换「完整标签名」，否则 `<in`… 会命中 `<integers`，
            // `<moment` 会命中 `<momentabout`（0x 会造出 `<plusi`/`<plusabout` 这种坏标签，
            // 替换后自然仍 unsupported —— 那是替换器的 bug，不是判据问题）。
            auto replace_tag = [](std::string& dst, const std::string& tag, const std::string& to) {
                for (const char* lead : {"</", "<"}) {
                    const std::string from = std::string(lead) + tag;
                    size_t at = 0;
                    while ((at = dst.find(from, at)) != std::string::npos) {
                        const size_t end = at + from.size();
                        const bool boundary =
                            end >= dst.size() ||
                            !(std::isalnum(static_cast<unsigned char>(dst[end])) ||
                              dst[end] == ':' || dst[end] == '-' || dst[end] == '_');
                        if (!boundary) { at = end; continue; }
                        dst.replace(at, from.size(), std::string(lead) + to);
                        at += std::string(lead).size() + to.size();
                    }
                }
            };

            size_t pos = 0;
            const std::string key = "\"math\": \"";
            while ((pos = json.find(key, pos)) != std::string::npos) {
                pos += key.size();
                std::string val;
                while (pos < json.size()) {
                    char c = json[pos++];
                    if (c == '\\' && pos < json.size()) {
                        char e = json[pos++];
                        if (e == 'n') val += '\n';
                        else if (e == 't') val += '\t';
                        else if (e == 'r') val += '\r';
                        else val += e;   // \" \\ \/ 等
                    } else if (c == '"') break;
                    else val += c;
                }
                if (val.empty()) continue;
                ++total;
                auto l = srmath::layout_mathml(val);
                if (l.unsupported != 0) ++bad;
                if (!l.ok) {
                    ++notOk;
                    std::printf("[not-ok] block=%d\n", total - 1);
                }

                const std::vector<std::string> unmapped = unmapped_tags(val);
                const bool hasUnpresentable = !unmapped.empty();
                if ((l.unsupported != 0) != hasUnpresentable) {
                    ++premiseMismatch;
                    std::printf("[premise-mismatch] block=%d engine_unsupported=%d "
                                "test_unpresentable=%d ok=%d unmapped_tags=",
                                total - 1, l.unsupported, hasUnpresentable ? 1 : 0, l.ok ? 1 : 0);
                    for (const auto& tag : unmapped) std::printf("%s,", tag.c_str());
                    std::printf("\n");
                }

                // 反向自证二：把表外标签全部换成表内运算符 plus 后必须归零。
                if (l.unsupported != 0) {
                    std::string mapped = val;
                    for (const auto& tag : unmapped) replace_tag(mapped, tag, "plus");
                    auto l2 = srmath::layout_mathml(mapped);
                    if (l2.unsupported != 0) {
                        ++mappedVariantBad;
                        std::printf("[mapped-variant-bad] block=%d after=%d residual_tags=",
                                    total - 1, l2.unsupported);
                        for (const auto& tag : unmapped_tags(mapped)) std::printf("%s,", tag.c_str());
                        std::printf("\n");
                    }
                }
            }
            std::printf("mathml corpus: %d blocks, unsupported=%d, not-ok=%d, "
                        "premise-mismatch=%d, mapped-variant-bad=%d\n",
                        total, bad, notOk, premiseMismatch, mappedVariantBad);
            CHECK(total >= 600);
            // 能力提升（不是放宽）：旧基线 bad==0 / not-ok==8 是「语义运算符没有字形」时代的数字。
            // 现在表内运算符出字形后，原本排不出来的 6 个块变成可渲染（216 plus、249 lambda+integers
            // +sin、366 eq+int+sin+cos、494 tendsto、582 neq+emptyset、588 infinity），
            // 只剩 57（mtext 里只有 input+svg）与 72（<mo>U+2061</mo> 零宽）仍是 not-ok；
            // unsupported 从 33 变成 34，多出来的正是 267 的 svg 之外 <image>（旧审计脚本按标签名
            // 排除外语内容，漏算了它；引擎规则是只跳过 annotation-xml / svg 子树）。
            CHECK(bad == EXPECTED_CONTENT_UNSUPPORTED);
            CHECK(notOk == 2);
            // 反向自证一：unsupported 与「块里确有表外标签」必须逐块等价。
            CHECK(premiseMismatch == 0);
            // 反向自证二：替换成表内运算符后必须归零。
            CHECK(mappedVariantBad == 0);
            CHECK(bad > 0);   // 防空断言：语料里确实存在表外标签块，否则上面两条是空转
        } else {
            std::printf("[SKIP] mathml corpus not found: %s\n", corpusPath.c_str());
        }
    }

    // 5d) 修复回归：分式基线=分数线；msqrt 多子元素隐式 mrow；文本实体解码；
    //     可伸展围栏（高行括号放大）。
    {
        auto frac = srmath::layout_mathml("<mfrac><mi>a</mi><mi>b</mi></mfrac>");
        CHECK(frac.ok);
        CHECK(frac.baseline <= frac.height / 2 + 6);   // 基线在数学轴下方（仍位于上半）

        // 连分式：外层基线不得随嵌套累加（旧实现取分母基线会累加到整塔底部）
        auto cf = srmath::layout_mathml(
            "<mfrac><mn>1</mn><mrow><msub><mi>a</mi><mn>1</mn></msub><mo>+</mo>"
            "<mfrac><mn>1</mn><mrow><msub><mi>a</mi><mn>2</mn></msub><mo>+</mo>"
            "<mfrac><mn>1</mn><msub><mi>a</mi><mn>3</mn></msub></mfrac>"
            "</mrow></mfrac></mrow></mfrac>");
        CHECK(cf.ok);
        CHECK(cf.baseline < 40);
        CHECK(cf.height > 90);

        // msqrt：多子元素按隐式 mrow，不得丢 1+x
        auto sq = srmath::layout_mathml("<msqrt><mn>1</mn><mo>+</mo><mi>x</mi></msqrt>");
        CHECK(sq.ok);
        int sqTexts = 0;
        for (const auto& op : sq.ops) if (op.kind == srmath::OpKind::Text) ++sqTexts;
        CHECK(sqTexts == 3);

        // 文本实体解码：&lt; → '<'
        auto ent = srmath::layout_mathml("<mo>&lt;</mo>");
        CHECK(ent.ok && ent.ops.size() == 1 && ent.ops[0].text == "<");

        // 伸展围栏：含分式的高行内括号字号放大
        auto st = srmath::layout_mathml(
            "<mrow><mo>(</mo><mfrac><mi>a</mi><mi>b</mi></mfrac><mo>)</mo></mrow>");
        CHECK(st.ok);
        int maxParen = 0;
        for (const auto& op : st.ops)
            if (op.kind == srmath::OpKind::Text && (op.text == "(" || op.text == ")"))
                maxParen = std::max(maxParen, op.size);
        CHECK(maxParen > 18);

        // stretchy="false" 不放大
        auto st2 = srmath::layout_mathml(
            "<mrow><mo stretchy=\"false\">(</mo>"
            "<mfrac><mi>a</mi><mi>b</mi></mfrac><mo stretchy=\"false\">)</mo></mrow>");
        CHECK(st2.ok);
        int maxParen2 = 0;
        for (const auto& op : st2.ops)
            if (op.kind == srmath::OpKind::Text && (op.text == "(" || op.text == ")"))
                maxParen2 = std::max(maxParen2, op.size);
        CHECK(maxParen2 == 18);
    }

    // 5e) Content MathML（语义层）呈现映射：表内出字形、表外整块降级（2026-12-22）
    // 背景：旧实现把语义标签当「已知」并按子序列扁平化，<eq/> 之类既无文本也无子节点，
    // 于是 `x = b + 2` 被排成 `xb2` 这种 token 串联的伪公式，而且 ok=true 会被真的
    // 栅格化、不进降级统计（假成功）。现在只有呈现表里的运算符出字形，表外一律
    // 计入 unsupported → 调用侧整块降级为 alt 文本。
    {
        // ① 全映射：运算符出字形，alt 文本带运算符，可渲染
        auto full = srmath::layout_mathml(
            "<apply><eq/><ci>x</ci>"
            "<apply><plus/><cn>2</cn><cn>3</cn></apply></apply>");
        CHECK(full.ok);
        CHECK(full.unsupported == 0);
        CHECK(full.alt.find('=') != std::string::npos);
        CHECK(full.alt.find('+') != std::string::npos);
        int fullTexts = 0;
        for (const auto& op : full.ops)
            if (op.kind == srmath::OpKind::Text) ++fullTexts;
        CHECK(fullTexts >= 4);   // '=' 'x' '+' '2' '3'

        // ② 含表外运算符（momentabout，qualifier 里仍无呈现映射的一个）：整块判为不可呈现。
        //    前提自证：先断言夹具标签**确实在表外**——将来谁把它加进表，这条先红并
        //    直接指出「夹具失效」，而不是让 unsupported>0 以一个像引擎回归的形态失败。
        //    （B 类补表后 quotient/rem 已变成表内，这条护栏正是靠先红提示夹具该换了。）
        CHECK(!srmath::content_tag_presentable("momentabout"));
        CHECK(srmath::content_tag_presentable("tendsto"));    // 表内哨兵：tendsto 现在有 → 字形
        CHECK(srmath::content_tag_presentable("factorial"));  // 表内哨兵：factorial 现在有 ! 字形
        CHECK(srmath::content_tag_presentable("quotient"));   // B 类补表哨兵：quotient 现在有 ÷ 字形
        CHECK(srmath::content_tag_presentable("mean"));       // B 类补表哨兵：mean 现在有 mean 字形
        auto unmapped = srmath::layout_mathml(
            "<apply><moment/><momentabout/><ci>x</ci></apply>");
        CHECK(unmapped.unsupported > 0);

        // ③ 只含 token 不含运算符：不受影响，仍正常渲染
        auto tokensOnly = srmath::layout_mathml("<mrow><ci>x</ci><cn>2</cn></mrow>");
        CHECK(tokensOnly.ok);
        CHECK(tokensOnly.unsupported == 0);

        // ④ 反向自证：同一块，把表内运算符换成表外，unsupported 必须由 0 变正。
        //    夹具前提自证同上：momentabout 必须在表外、plus 必须在表内。
        CHECK(!srmath::content_tag_presentable("momentabout"));
        CHECK(srmath::content_tag_presentable("plus"));
        auto mapped = srmath::layout_mathml(
            "<apply><plus/><ci>x</ci><cn>2</cn></apply>");
        auto notMapped = srmath::layout_mathml(
            "<apply><moment/><momentabout/><ci>x</ci><cn>2</cn></apply>");
        CHECK(mapped.unsupported == 0);
        CHECK(notMapped.unsupported > mapped.unsupported);
    }

    // 5h) mpadded 的 lspace / voffset（Core §3.3.6）：lspace 加宽并右移内容，voffset 正值向上。
    {
        auto plain = srmath::layout_mathml("<mrow><mi>x</mi></mrow>", nullptr, 100);
        auto pad = srmath::layout_mathml(
            "<mrow><mpadded lspace=\"1em\"><mi>x</mi></mpadded></mrow>", nullptr, 100);
        CHECK(plain.ok && pad.ok);
        CHECK(!plain.ops.empty() && !pad.ops.empty());
        CHECK(pad.width == plain.width + 100);            // lspace 1em @ fs=100 = 100px
        CHECK(pad.ops[0].x == plain.ops[0].x + 100);       // 内容右移，不是只加宽
        // voffset 是「内容相对**基线**」的位移，绝对 y 会被 layout_mathml 的墨迹归一化吃掉，
        // 所以拿同一行里的兄弟节点做参照量（相对位移不受归一化影响）。
        auto rel = [](const char* m) {
            const auto l = srmath::layout_mathml(m, nullptr, 100);
            return l.ops.size() >= 2 ? l.ops[1].y - l.ops[0].y : 0;   // x 相对 a
        };
        const int relPlain = rel("<mrow><mi>a</mi><mi>x</mi></mrow>");
        const int relUp = rel("<mrow><mi>a</mi><mpadded voffset=\"0.5em\"><mi>x</mi></mpadded></mrow>");
        CHECK(relUp == relPlain - 50);                     // 正值向上 ⇒ x 的基线相对 a 抬高 50px
        // 「改前必须红」的对照：旧实现是「平移内容」，而绝对 y 会被墨迹归一化重新定义，
        // 所以旧观测量恒等于 0 位移。这一条把旧观测量钉成**不变量**：将来谁把 voffset 改回
        // 平移内容，relUp 会红而这条仍绿——两条一起才定位得准，避免新判据变成另一种恒绿。
        const int absPlain = srmath::layout_mathml("<mrow><mi>a</mi><mi>x</mi></mrow>", nullptr, 100).ops[1].y;
        const int absUp = srmath::layout_mathml(
            "<mrow><mi>a</mi><mpadded voffset=\"0.5em\"><mi>x</mi></mpadded></mrow>", nullptr, 100).ops[1].y;
        CHECK(absUp == absPlain);
        const int relDown = rel("<mrow><mi>a</mi><mpadded voffset=\"-0.2em\"><mi>x</mi></mpadded></mrow>");
        CHECK(relDown == relPlain + 20);                   // 负值向下
    }

    // 5i) <math alttext>：降级时用作者给的替代文本，而不是 token 拼接。
    {
        const std::string h =
            "<p><math alttext=\"a over b\"><apply><moment/><ci>a</ci></apply></math></p>";
        auto r = srmath::rewrite_math(h, nullptr);         // 不栅格化 ⇒ 走降级分支
        CHECK(r.stats.mathml_blocks == 1);
        CHECK(r.stats.fallback_text == 1);
        CHECK(r.html.find("a over b") != std::string::npos);
        // 约束②：有 annotation 时优先 annotation 文本，alttext 让位。
        auto r3 = srmath::rewrite_math(
            "<p><math alttext=\"ALT-TEXT-WINS?\"><semantics><apply><moment/><ci>a</ci>"
            "</apply><annotation encoding=\"application/x-tex\">a^{2}+1</annotation>"
            "</semantics></math></p>", nullptr);
        CHECK(r3.html.find("a^{2}+1") != std::string::npos);
        CHECK(r3.html.find("ALT-TEXT-WINS?") == std::string::npos);
        // 约束①：超长 alttext 必须被截断并加省略号，不许原样塞进页面。
        std::string long_alt(400, 'A');
        auto r4 = srmath::rewrite_math(
            "<p><math alttext=\"" + long_alt + "\"><apply><moment/><ci>a</ci></apply></math></p>",
            nullptr);
        CHECK(r4.html.find(long_alt) == std::string::npos);
        CHECK(r4.html.find("\xE2\x80\xA6") != std::string::npos);   // … 省略号
        // 反向：短 alttext 不该被加省略号。
        auto r5 = srmath::rewrite_math(
            "<p><math alttext=\"a over b\"><apply><moment/><ci>a</ci></apply></math></p>",
            nullptr);
        CHECK(r5.html.find("a over b") != std::string::npos);
        CHECK(r5.html.find("\xE2\x80\xA6") == std::string::npos);

        // 反向：没有 alttext 时仍用引擎拼的 alt（不然这条断言是恒真的）。
        auto r2 = srmath::rewrite_math(
            "<p><math><apply><moment/><ci>a</ci></apply></math></p>", nullptr);
        CHECK(r2.html.find("a over b") == std::string::npos);
        CHECK(r2.stats.fallback_text == 1);
    }

    // 5j) accent / accentunder（Core §3.4.2）：重音符贴得更近、且缺省时按字符自动判定；
    //     上下限（accent="false"）保留原间隙。改前这三个高度应完全相等——真机基线实测
    //     56px 下 accent 两侧都是 92px 间隙、accentunder 都是 31px（见 reports/SIMP-10.md）。
    {
        auto h = [](const char* m) { return srmath::layout_mathml(m, nullptr, 100).height; };
        const int acc = h("<mrow><mover accent=\"true\"><mi>x</mi><mo>^</mo></mover></mrow>");
        const int lim = h("<mrow><mover accent=\"false\"><mi>x</mi><mo>^</mo></mover></mrow>");
        const int dflt = h("<mrow><mover><mi>x</mi><mo>^</mo></mover></mrow>");
        // 重音符把字形盒压到 0.3em，高度必须严格小于当作上下限时的高度。
        CHECK(acc < lim);
        // 缺省判定：'^' 是常见重音符 ⇒ 与显式 accent="true" 同高（防「只有写了属性才生效」）。
        CHECK(dflt == acc);
        const int uacc = h("<mrow><munder accentunder=\"true\"><mi>x</mi><mo>^</mo></munder></mrow>");
        const int ulim = h("<mrow><munder accentunder=\"false\"><mi>x</mi><mo>^</mo></munder></mrow>");
        CHECK(uacc < ulim);
        // 非重音符的 overscript（如 'abc' 文本）不该被当重音符压缩：显式 false 与缺省同高。
        const int tdef = h("<mrow><mover><mi>x</mi><mtext>abc</mtext></mover></mrow>");
        const int tlim = h("<mrow><mover accent=\"false\"><mi>x</mi><mtext>abc</mtext></mover></mrow>");
        CHECK(tdef == tlim);
    }

    // 5g) MathML Core 运算符字典（附录 B）：表内字符用自己的 lspace/rspace，且 form 影响间距。
    //     期望值直接来自附录 B：'-' infix lspace=rspace=0.2222em、'=' infix 0.2778em、
    //     '-' prefix 两侧均为 0。fs=100 时分别是 22/22px 与 28/28px。
    {
        auto w = [](const char* m) { return srmath::layout_mathml(m, nullptr, 100).width; };
        const int a = w("<mrow><mi>a</mi></mrow>");
        const int x = w("<mrow><mi>x</mi></mrow>");
        const int minus = w("<mrow><mo>-</mo></mrow>");
        const int prefix = w("<mrow><mo>-</mo><mi>x</mi></mrow>");
        const int infix = w("<mrow><mi>a</mi><mo>-</mo><mi>x</mi></mrow>");
        const int rel = w("<mrow><mi>a</mi><mo>=</mo><mi>x</mi></mrow>");
        // 前缀形态：'-' prefix 的 lspace/rspace 都是 0 ⇒ 与「-x」直接相接宽度相等。
        CHECK(prefix == minus + x);
        // 中缀形态：两侧各 0.2222em ⇒ 比前缀多 44px（22+22）。
        CHECK(infix - (a + minus + x) == 44);
        // 关系符 '=' 两侧各 0.2778em ⇒ 比 '-' 的中缀间距宽（56 vs 44）。
        CHECK(rel - (a + minus + x) == 56);
        // 方向性断言：中缀严格宽于前缀（用同一个 'x' 右侧操作数）。
        CHECK(infix > prefix);
    }

    // 5f) KaTeX 装饰层剥离：katex-html 整棵 span 树必须消失，MathML 层保留可栅格化
    {
        const std::string html =
            "<p><span class=\"katex\">"
            "<span class=\"katex-mathml\"><math><mfrac><mi>a</mi><mi>b</mi></mfrac></math></span>"
            "<span class=\"katex-html\" aria-hidden=\"true\">"
            "<span class=\"mord\">a</span><span class=\"frac-line\"></span>"
            "<span class=\"mord\">b</span></span>"
            "</span></p>";
        auto out = srmath::rewrite_math(html, {});
        CHECK(out.html.find("katex-html") == std::string::npos);
        CHECK(out.html.find("frac-line") == std::string::npos);
        CHECK(out.html.find("katex-mathml") != std::string::npos);   // 语义层保留
        CHECK(out.stats.mathml_blocks == 1);
        // 反向自证：不剥时装饰层的文本一定留在文档里（否则上面的断言是空断言）
        CHECK(html.find("katex-html") != std::string::npos);
    }

    run_math_goldens(update_golden);
    std::printf("%s\n", g_golden_tally.line().c_str());

    if (g_fail == 0) std::printf("test_math_raster: OK\n");
    if (!sr_test::cleanup_temp("math_raster", "test_math_raster")) {
        std::printf("FAIL: temp artifacts not cleaned\n");
        ++g_fail;
    }
    return g_fail == 0 ? 0 : 1;
}
