// test_golden_diff.cpp —— 金样本两层判据的单元测试（SIMP-27）
//
// 为什么需要这些用例：判据本身如果判错，方向正好相反——把有意改动判红、把真回归判绿。
// 所以这里固定住「两种方向」的语义，每一条都写明它锁的是什么：
//   · 抗锯齿/覆盖度差异、≤2 级色差、1px 取整位移 → 必须通过；
//   · 2px 内容位移、整体调暗 ≥3 级、缺字（内部缺墨）、整行错位 → 必须判红；
//   · 行末移动/行数 ±1 → 必须给出可读的行级清单（LayoutChange），默认只报不拦。
//
// 合成样本的版面刻意做成「等宽字块 + 固定行距」，这样行数、行首、行末、墨块数都是
// 解析可算的，断言不依赖渲染栈，跑得也快（整套 < 1 s）。
#include "../support/golden_diff.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using golden::Image;

namespace {

// 产物只许落工作区内（CREW 硬边界：禁用系统临时目录）。用编译期注入的源码根拼 .build/_testtmp/。
fs::path golden_tmp_dir() {
#ifdef SR_GOLDEN_SOURCE_DIR
    const fs::path dir = fs::path(SR_GOLDEN_SOURCE_DIR) / ".build" / "_testtmp" / "golden_diff";
#else
    const fs::path dir = fs::path(".build/_testtmp/golden_diff");
#endif
    std::error_code ec;
    fs::create_directories(dir, ec);
    return dir;
}

int g_fail = 0;
int g_pass = 0;

void check(bool ok, const std::string& what) {
    if (ok) { std::printf("[PASS] %s\n", what.c_str()); ++g_pass; }
    else { std::printf("[FAIL] %s\n", what.c_str()); ++g_fail; }
}

bool contains(const std::string& text, const char* needle) { return text.find(needle) != std::string::npos; }

// ---- 合成页面 ----
struct PageSpec {
    int width = 400;
    int height = 225;
    int lines = 8;
    int line_top = 12;
    int line_pitch = 22;
    int start_x = 20;
    int glyph_w = 6;
    int glyph_h = 11;
    int glyph_gap = 2;
    int glyphs = 40;
};

void fill(Image& image, int level) {
    for (auto& value : image.rgb) value = static_cast<std::uint8_t>(level);
}

void fill_rect(Image& image, int x0, int y0, int x1, int y1, int level) {
    for (int y = std::max(0, y0); y <= std::min(image.height - 1, y1); ++y) {
        for (int x = std::max(0, x0); x <= std::min(image.width - 1, x1); ++x) {
            const std::size_t i = (static_cast<std::size_t>(y) * image.width + x) * 3;
            image.rgb[i + 0] = image.rgb[i + 1] = image.rgb[i + 2] = static_cast<std::uint8_t>(level);
        }
    }
}

void draw_line(Image& image, const PageSpec& spec, int line_index, int first_glyph, int glyph_count, int shift_x) {
    const int top = spec.line_top + line_index * spec.line_pitch;
    for (int g = first_glyph; g < first_glyph + glyph_count; ++g) {
        const int x = spec.start_x + shift_x + g * (spec.glyph_w + spec.glyph_gap);
        fill_rect(image, x, top, x + spec.glyph_w - 1, top + spec.glyph_h - 1, 30);
    }
}

Image make_page(const PageSpec& spec, int line_count = -1) {
    Image image;
    image.width = spec.width;
    image.height = spec.height;
    image.rgb.assign(static_cast<std::size_t>(spec.width) * spec.height * 3, 255);
    const int lines = line_count < 0 ? spec.lines : line_count;
    for (int i = 0; i < lines; ++i) draw_line(image, spec, i, 0, spec.glyphs, 0);
    return image;
}

long ink_pixels(const Image& image) {
    long count = 0;
    for (std::size_t i = 0; i < image.rgb.size(); i += 3)
        if (image.rgb[i] < 200) ++count;
    return count;
}

Image darken(const Image& source, int levels) {
    Image out = source;
    for (auto& value : out.rgb)
        value = static_cast<std::uint8_t>(std::max(0, static_cast<int>(value) - levels));
    return out;
}

Image shift(const Image& source, int dx) {
    Image out;
    out.width = source.width;
    out.height = source.height;
    out.rgb.assign(source.rgb.size(), 255);
    for (int y = 0; y < source.height; ++y) {
        for (int x = 0; x < source.width; ++x) {
            const int sx = x - dx;
            if (sx < 0 || sx >= source.width) continue;
            const std::size_t s = (static_cast<std::size_t>(y) * source.width + sx) * 3;
            const std::size_t d = (static_cast<std::size_t>(y) * source.width + x) * 3;
            out.rgb[d + 0] = source.rgb[s + 0];
            out.rgb[d + 1] = source.rgb[s + 1];
            out.rgb[d + 2] = source.rgb[s + 2];
        }
    }
    return out;
}

// 覆盖率抗锯齿的圆盘：sample_axis 越大，边缘越接近解析覆盖度。
Image make_disc(int size, int radius, int sample_axis) {
    Image image;
    image.width = size;
    image.height = size;
    image.rgb.assign(static_cast<std::size_t>(size) * size * 3, 255);
    const double center = (size - 1) * 0.5;
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            int inside = 0;
            for (int sy = 0; sy < sample_axis; ++sy) {
                for (int sx = 0; sx < sample_axis; ++sx) {
                    const double px = x + (sx + 0.5) / sample_axis;
                    const double py = y + (sy + 0.5) / sample_axis;
                    const double dx = px - center;
                    const double dy = py - center;
                    if (dx * dx + dy * dy <= static_cast<double>(radius) * radius) ++inside;
                }
            }
            const double coverage = static_cast<double>(inside) / (sample_axis * sample_axis);
            const int level = static_cast<int>(std::lround(255.0 * (1.0 - coverage) + 30.0 * coverage));
            const std::size_t i = (static_cast<std::size_t>(y) * size + x) * 3;
            image.rgb[i + 0] = image.rgb[i + 1] = image.rgb[i + 2] = static_cast<std::uint8_t>(level);
        }
    }
    return image;
}

} // namespace

int main() {
    const golden::Criteria criteria = golden::default_criteria();
    const PageSpec spec;
    const Image base = make_page(spec);

    // 空断言防线：必须先证明被测图真的有墨、行数符合构造。
    check(ink_pixels(base) > 3000, "合成样本有墨（ink_pixels > 3000）");
    check(golden::analyze(base, criteria).line_count == spec.lines,
          "结构层识别出 " + std::to_string(spec.lines) + " 行正文");

    // ---- 1. 完全一致 → PASS ----
    {
        const golden::Report report = golden::compare(base, base, criteria);
        check(report.verdict.kind == golden::Verdict::Pass, "相同图 → PASS");
        check(report.identical && report.perceptual.diff_pixels == 0, "相同图 → 逐字节相同且差异像素 0");
        check(report.perceptual.dhash_distance == 0 && report.perceptual.ahash_distance == 0,
              "相同图 → 指纹距 0");
    }

    // ---- 2. 整帧调暗 1 级 → PASS（≤2 级色差容差） ----
    {
        const golden::Report report = golden::compare(base, darken(base, 1), criteria);
        check(report.verdict.kind == golden::Verdict::Pass, "调暗 1 级 → PASS");
        check(report.perceptual.mean_abs_diff > 0.9 && report.perceptual.mean_abs_diff < 1.1,
              "调暗 1 级 → 平均差 ≈ 1.0");
        check(report.perceptual.diff_pixels == 0, "调暗 1 级 → 差异像素 0（在 color_tolerance 内）");
    }

    // ---- 3. 整帧调暗 6 级 → REGRESSION（色调漂移） ----
    {
        const golden::Report report = golden::compare(base, darken(base, 6), criteria);
        check(report.verdict.kind == golden::Verdict::Regression, "调暗 6 级 → REGRESSION");
        check(report.verdict.failed(criteria), "调暗 6 级 → failed() 为真");
        const std::string text = golden::format_text("a.ppm", "b.ppm", report, criteria);
        check(contains(text, "色调漂移"), "调暗 6 级 → 理由写明「色调漂移」");
    }

    // ---- 4. 人为注入 2px 位移 → REGRESSION（内容位移） ----
    {
        const golden::Report report = golden::compare(base, shift(base, 2), criteria);
        check(report.verdict.kind == golden::Verdict::Regression, "2px 位移 → REGRESSION");
        check(report.perceptual.best_dx == 2, "2px 位移 → 对齐位移识别为 dx=2");
        const std::string text = golden::format_text("a.ppm", "b.ppm", report, criteria);
        check(contains(text, "内容位移"), "2px 位移 → 理由写明「内容位移」");
    }

    // ---- 5. 1px 位移 → 不判红（亚像素/取整差） ----
    {
        const golden::Report report = golden::compare(base, shift(base, 1), criteria);
        check(!report.verdict.failed(criteria), "1px 位移 → 不判失败");
        check(report.perceptual.best_dx == 1, "1px 位移 → 对齐位移识别为 dx=1");
        check(report.perceptual.mean_abs_diff < 0.5, "1px 位移 → 对齐后平均差 < 0.5（位移被解释掉）");
    }

    // ---- 6. 抗锯齿（覆盖度精度不同）→ PASS ----
    {
        const Image aa4 = make_disc(200, 60, 4);
        const Image aa8 = make_disc(200, 60, 8);
        const golden::Report report = golden::compare(aa4, aa8, criteria);
        check(report.verdict.kind == golden::Verdict::Pass, "抗锯齿精度差（4x vs 8x 覆盖率）→ PASS");
        check(report.perceptual.diff_pixels > 0 && report.perceptual.diff_pixels < 1000,
              "抗锯齿样本确实有边缘差异（0 < 差异像素 < 1000）");
        check(report.perceptual.mean_abs_diff < 0.5, "抗锯齿样本 → 平均差 < 0.5");
    }

    // ---- 7. 缺字（内部缺墨）→ REGRESSION ----
    {
        Image missing = base;
        // 抹掉第 5 行中间的一个字块（左边与右边都还有字 → 内部缺口）。
        fill_rect(missing, spec.start_x + 12 * (spec.glyph_w + spec.glyph_gap), spec.line_top + 4 * spec.line_pitch,
                  spec.start_x + 12 * (spec.glyph_w + spec.glyph_gap) + spec.glyph_w - 1,
                  spec.line_top + 4 * spec.line_pitch + spec.glyph_h - 1, 255);
        const golden::Report report = golden::compare(base, missing, criteria);
        check(report.verdict.kind == golden::Verdict::Regression, "缺字（内部缺墨 6px）→ REGRESSION");
        const std::string text = golden::format_text("a.ppm", "b.ppm", report, criteria);
        check(contains(text, "缺墨"), "缺字 → 理由写明「缺墨」并给出 x 区间");
        check(contains(text, "第 5 行"), "缺字 → 定位到第 5 行");
    }

    // ---- 8. 行末多一个字 → LAYOUT-CHANGE（默认只报不拦） ----
    {
        Image extended = base;
        draw_line(extended, spec, 1, spec.glyphs, 1, 0);
        const golden::Report report = golden::compare(base, extended, criteria);
        check(report.verdict.kind == golden::Verdict::LayoutChange, "行末多一字 → LAYOUT-CHANGE");
        check(!report.verdict.failed(criteria), "LAYOUT-CHANGE 默认不判失败");
        bool found = false;
        for (const golden::LineDelta& delta : report.line_deltas)
            if (delta.line == 2 && delta.end_dx >= 8) found = true;
        check(found, "行末多一字 → 第 2 行行末 +8px 记录在案");
        const std::string text = golden::format_text("a.ppm", "b.ppm", report, criteria);
        check(contains(text, "第 2 行") && contains(text, "行末+8px"), "行级清单可读：第 2 行 行末+8px");
        golden::Criteria strict = criteria;
        strict.layout_change_is_failure = true;
        check(report.verdict.failed(strict), "严格模式（layout_change_is_failure=1）→ 同一个 LAYOUT-CHANGE 判失败");
    }

    // ---- 9. 整行错位（缩进变化）→ REGRESSION ----
    {
        Image indented = base;
        // 第 3 行整行右移 6px（先擦掉原行再画）。
        fill_rect(indented, 0, spec.line_top + 2 * spec.line_pitch, spec.width - 1,
                  spec.line_top + 2 * spec.line_pitch + spec.glyph_h - 1, 255);
        draw_line(indented, spec, 2, 0, spec.glyphs, 6);
        const golden::Report report = golden::compare(base, indented, criteria);
        check(report.verdict.kind == golden::Verdict::Regression, "整行右移 6px → REGRESSION");
        const std::string text = golden::format_text("a.ppm", "b.ppm", report, criteria);
        check(contains(text, "行首移动"), "整行右移 → 理由写明「行首移动」");
    }

    // ---- 10. 行数 +1 → LAYOUT-CHANGE（行数变化 1 行） ----
    {
        const Image extra = make_page(spec, spec.lines + 1);
        const golden::Report report = golden::compare(base, extra, criteria);
        check(report.verdict.kind == golden::Verdict::LayoutChange, "行数 +1 → LAYOUT-CHANGE");
        const std::string text = golden::format_text("a.ppm", "b.ppm", report, criteria);
        check(contains(text, "行数 8 → 9"), "行数变化写进理由");
    }

    // ---- 11. 尺寸不同 → REGRESSION ----
    {
        PageSpec other = spec;
        other.width = spec.width + 10;
        const Image resized = make_page(other);
        const golden::Report report = golden::compare(base, resized, criteria);
        check(report.verdict.kind == golden::Verdict::Regression, "尺寸不同 → REGRESSION");
    }

    // ---- 12. 参数来自配置文件（不是硬编码） ----
    {
        const fs::path out = golden_tmp_dir();
        const fs::path ini = out / "criteria-loose.ini";
        {
            std::ofstream file(ini, std::ios::trunc);
            file << "[perceptual]\ntone_median_max = 100\nlarge_diff_ratio_max = 1.0\n"
                    "max_diff_ratio = 1.0\n";
            file << "[structure]\nline_start_tolerance_px = 12\n";
            file << "unknown_key = 1\n";
            file << "[verdict]\nlayout_change_is_failure = 0\n";
        }
        const golden::CriteriaLoad load = golden::load_criteria(ini.string());
        check(load.loaded, "判据配置能读到");
        check(load.criteria.tone_median_max == 100.0 && load.criteria.large_diff_ratio_max == 1.0 &&
                  load.criteria.max_diff_ratio == 1.0,
              "判据配置覆盖 tone_median_max / large_diff_ratio_max / max_diff_ratio");
        check(load.criteria.color_tolerance == criteria.color_tolerance, "未配置的键保留默认值");
        bool warned = false;
        for (const std::string& warning : load.warnings)
            if (contains(warning, "未知键")) warned = true;
        check(warned, "未知键给出警告（不静默）");
        const golden::Report report = golden::compare(base, darken(base, 6), load.criteria);
        check(report.verdict.kind == golden::Verdict::Pass,
              "放宽 tone_median_max 后同一个调暗 6 级样本 → PASS（证明阈值不再硬编码）");

        const golden::CriteriaLoad missing = golden::load_criteria((out / "no-such-file.ini").string());
        check(!missing.loaded && !missing.warnings.empty(), "配置文件缺失 → 落默认值并给出警告");
    }

    // ---- 13. 字符级断行点哈希（文字通道） ----
    {
        const std::vector<std::int64_t> a = {40, 82, 123, 165};
        const std::vector<std::int64_t> b = {40, 82, 123, 165};
        const std::vector<std::int64_t> c = {40, 82, 126, 165};
        check(golden::break_hash_from_offsets(a) == golden::break_hash_from_offsets(b),
              "断行点哈希：相同字符偏移 → 相同哈希");
        check(golden::break_hash_from_offsets(a) != golden::break_hash_from_offsets(c),
              "断行点哈希：第 3 行断行点差 3 字 → 哈希不同");
    }

    // ---- 14. 版式不变式 JSON golden：1 DIP 位移 / 字号 +1px 必须红，重算必须绿 ----
    {
        const golden::LayoutGolden golden_base = golden::layout_fingerprint(base, criteria, "page");
        check(golden_base.line_count == spec.lines && golden_base.first_indent_px == spec.start_x &&
                  golden_base.line_height_px == spec.glyph_h,
              "版式指纹：行数 / 首行缩进 / 行高与构造一致");

        golden::LayoutGolden parsed;
        std::string parse_error;
        const bool parsed_ok = golden::parse_layout_json(golden::layout_json(golden_base), parsed, parse_error);
        check(parsed_ok && parsed.line_count == golden_base.line_count &&
                  parsed.first_indent_px == golden_base.first_indent_px &&
                  parsed.line_height_px == golden_base.line_height_px &&
                  parsed.ink_bbox[0] == golden_base.ink_bbox[0] && parsed.dhash == golden_base.dhash &&
                  parsed.md5 == golden_base.md5,
              "版式指纹 JSON 往返一致（含 dhash / md5）");

        const golden::LayoutDiff same = golden::compare_layout(
            golden_base, golden::layout_fingerprint(base, criteria, "page"), criteria);
        check(same.equal, "同一页重算 → 版式不变式自动通过");

        // 「挪 1 DIP」在 scale=1 下就是整页横移 1px：包围盒与首行缩进都必须变。
        const golden::LayoutDiff shifted = golden::compare_layout(
            golden_base, golden::layout_fingerprint(shift(base, 1), criteria, "page"), criteria);
        check(!shifted.equal, "整页挪 1px（=1 DIP @scale 1）→ 版式不变式报红");
        bool named_field = false;
        for (const std::string& reason : shifted.reasons)
            if (contains(reason, "首行缩进") || contains(reason, "墨迹包围盒")) named_field = true;
        check(named_field, "1px 位移的理由指到具体字段（首行缩进 / 包围盒），不是「图不同」");

        // 「字号改 1px」：字块高度 11 → 12，行高随之变化。
        PageSpec taller = spec;
        taller.glyph_h = spec.glyph_h + 1;
        const golden::LayoutDiff bigger = golden::compare_layout(
            golden_base, golden::layout_fingerprint(make_page(taller), criteria, "page"), criteria);
        check(!bigger.equal, "字号 +1px（字块高 11→12）→ 版式不变式报红");
        bool named_height = false;
        for (const std::string& reason : bigger.reasons)
            if (contains(reason, "行高")) named_height = true;
        check(named_height, "字号变化的理由指到「行高」");

        check(golden_base.lines.size() == static_cast<std::size_t>(spec.lines) &&
                  golden_base.lines[0].left == spec.start_x,
              "版式指纹带逐行块坐标（lines 数与首行左边界一致）");
        check(parsed.lines.size() == golden_base.lines.size() &&
                  parsed.lines[2].top == golden_base.lines[2].top &&
                  parsed.lines[2].right == golden_base.lines[2].right,
              "逐行块坐标 JSON 往返一致");

        // 定位「哪一块变了」：只把第 3 行整行下移 2px，理由必须指名第 3 行与它的行带。
        {
            Image nudged = base;
            const int top = spec.line_top + 2 * spec.line_pitch;
            fill_rect(nudged, 0, top - 1, spec.width - 1, top + spec.glyph_h + 2, 255); // 擦掉原行带
            for (int g = 0; g < spec.glyphs; ++g) {                                   // 在 +2px 处重画
                const int x = spec.start_x + g * (spec.glyph_w + spec.glyph_gap);
                fill_rect(nudged, x, top + 2, x + spec.glyph_w - 1, top + 2 + spec.glyph_h - 1, 30);
            }
            const golden::LayoutDiff located = golden::compare_layout(
                golden_base, golden::layout_fingerprint(nudged, criteria, "page"), criteria);
            check(!located.equal && located.changed_lines >= 1, "单行下移 2px → 版式不变式报红");
            bool names_line = false;
            for (const std::string& reason : located.reasons)
                if (contains(reason, "第 3 行") && contains(reason, "纵向")) names_line = true;
            check(names_line, "定位到具体行：理由写明「第 3 行 … 纵向」");
            check(located.changed_top >= 0 && located.changed_bottom > located.changed_top,
                  "给出变化行带 y 范围（哪一块变了）");
        }

        golden::LayoutGolden junk;
        std::string junk_error;
        check(!golden::parse_layout_json("{\"sample\": \"x\"}", junk, junk_error) && !junk_error.empty(),
              "坏 JSON → 解析失败并给出原因（不静默）");
    }

    // 真实样本（.build 下的圆角抗锯齿对照）不进 ctest：它依赖另一个线程的构建产物，
    // 缺了就只能是 SKIP，而 SKIP 在本队算失败。同类差异已由第 6 组合成用例覆盖。

    std::printf("\n==== golden_diff: %d passed, %d failed ====\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
