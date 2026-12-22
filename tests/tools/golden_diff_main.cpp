// golden_diff —— 像素回归两层判据的命令行入口（SIMP-27）
//
// 用法：
//   golden_diff <基准.ppm> <当前.ppm> [选项]
//     --criteria <path>   判据配置（默认 SR_GOLDEN_CRITERIA > 编译期目录 > tests/golden/criteria.ini）
//     --json              输出 JSON（集成线聚合用）
//     --max-lines <n>     文本报告里行级清单最多几条（默认 12）
//     --fingerprint <img> 只打印该图的结构指纹（不含比对），用于给报告留证据
//   golden_diff --index <目录> --golden <dir>                        批量把目录里的 *.ppm 采成 JSON 基线
//   golden_diff --update --golden <dir> [--sample <名>] <img.ppm>   重录单个样本的 JSON 基线
//   golden_diff --golden <dir> [--sample <名>] <img.ppm>            与 JSON 基线逐字段精确比对
//   （版式不变式 0 容差：整页挪 1 DIP / 字号改 1px 都会改到行数/首行缩进/行高/墨迹包围盒之一）
//     --quiet             只输出判定行
//
// 退出码：0 PASS；1 REGRESSION（或严格模式下 LayoutChange）；2 LAYOUT-CHANGE（版式变化，
//         默认只报不拦，但脚本必须能与 PASS 区分开）；3 用法/IO 错误。
// 无论走哪个码，末行都会打印 golden: PASS=n LAYOUT-CHANGE=n REGRESSION=n 便于批处理汇总。
#include "../support/golden_diff.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace {

int usage() {
    std::fprintf(stderr,
                 "用法: golden_diff <基准.ppm> <当前.ppm> [--criteria <path>] [--json] "
                 "[--max-lines <n>] [--quiet]\n"
                 "      golden_diff --fingerprint <image.ppm> [--criteria <path>]\n"
                 "      golden_diff --index <目录> --golden <输出目录>   批量采集目录里所有 *.ppm 的 JSON 基线\n"
                 "      golden_diff --update --golden <目录> [--sample <名>] <img.ppm>  重录单个样本\n"
                 "退出码: 0=PASS 1=REGRESSION 2=LAYOUT-CHANGE 3=用法/IO\n");
    return 3;
}

void print_fingerprint(const golden::Image& image, const golden::Structure& structure) {
    std::printf("尺寸 %dx%d\n", image.width, image.height);
    std::printf("行数 %d 章高 %d（y=%d..%d）行高中位 %d 断行哈希 %016llx\n", structure.line_count,
                structure.chapter_height, structure.chapter_top, structure.chapter_bottom,
                structure.line_height_median, static_cast<unsigned long long>(structure.break_hash));
    for (std::size_t i = 0; i < structure.lines.size(); ++i) {
        const golden::TextLine& line = structure.lines[i];
        std::printf("  第 %2d 行 top=%d bottom=%d 高=%d x=%d..%d 宽=%d 墨块=%d\n",
                    static_cast<int>(i) + 1, line.top, line.bottom, line.bottom - line.top + 1,
                    line.left, line.right, line.right - line.left + 1, line.runs);
    }
}

} // namespace

int main(int argc, char** argv) {
    const char* criteria_file = nullptr;
    const char* fingerprint = nullptr;
    const char* golden_dir = nullptr;
    const char* index_dir = nullptr;
    const char* sample_name = nullptr;
    bool update = false;
    bool json = false;
    bool quiet = false;
    int max_lines = 12;
    std::string images[2];
    int image_count = 0;

    for (int i = 1; i < argc; ++i) {
        const char* arg = argv[i];
        if (std::strcmp(arg, "--criteria") == 0 && i + 1 < argc) criteria_file = argv[++i];
        else if (std::strcmp(arg, "--json") == 0) json = true;
        else if (std::strcmp(arg, "--quiet") == 0) quiet = true;
        else if (std::strcmp(arg, "--max-lines") == 0 && i + 1 < argc) max_lines = std::atoi(argv[++i]);
        else if (std::strcmp(arg, "--fingerprint") == 0 && i + 1 < argc) fingerprint = argv[++i];
        else if (std::strcmp(arg, "--golden") == 0 && i + 1 < argc) golden_dir = argv[++i];
        else if (std::strcmp(arg, "--sample") == 0 && i + 1 < argc) sample_name = argv[++i];
        else if (std::strcmp(arg, "--update") == 0) update = true;
        else if (std::strcmp(arg, "--index") == 0 && i + 1 < argc) index_dir = argv[++i];
        else if (std::strcmp(arg, "-h") == 0 || std::strcmp(arg, "--help") == 0) return usage();
        else if (arg[0] == '-') {
            std::fprintf(stderr, "未知选项: %s\n", arg);
            return usage();
        } else if (image_count < 2) {
            images[image_count++] = arg;
        } else {
            std::fprintf(stderr, "多余的参数: %s\n", arg);
            return usage();
        }
    }

    const golden::CriteriaLoad load =
        golden::load_criteria(criteria_file ? std::string(criteria_file) : golden::criteria_path());
    for (const std::string& warning : load.warnings) std::fprintf(stderr, "警告: %s\n", warning.c_str());
    const golden::Criteria& criteria = load.criteria;

    if (fingerprint) {
        golden::Image image;
        if (!golden::load_ppm(fingerprint, image)) {
            std::fprintf(stderr, "读不到图像: %s\n", fingerprint);
            return 3;
        }
        print_fingerprint(image, golden::analyze(image, criteria));
        return 0;
    }
    // ---- 批量采集：把一目录的 *.ppm 逐个写成 JSON 基线（全量基线采集用，不新增脚本） ----
    if (index_dir) {
        if (!golden_dir) {
            std::fprintf(stderr, "--index 需要配合 --golden <输出目录>\n");
            return usage();
        }
        std::error_code ec;
        std::filesystem::create_directories(golden_dir, ec);
        int written = 0;
        int skipped = 0;
        for (const auto& entry : std::filesystem::directory_iterator(index_dir, ec)) {
            if (!entry.is_regular_file()) continue;
            const std::string path = entry.path().string();
            if (entry.path().extension() != ".ppm") continue;
            golden::Image image;
            if (!golden::load_ppm(path, image)) {
                std::fprintf(stderr, "读不到图像: %s\n", path.c_str());
                ++skipped;
                continue;
            }
            const std::string sample = entry.path().stem().string();
            const golden::LayoutGolden fingerprint = golden::layout_fingerprint(image, criteria, sample);
            const std::string out_path = std::string(golden_dir) + "/" + sample + ".json";
            std::ofstream out(out_path, std::ios::binary | std::ios::trunc);
            if (!out) {
                std::fprintf(stderr, "写不了基线: %s\n", out_path.c_str());
                return 3;
            }
            out << golden::layout_json(fingerprint);
            std::printf("[golden-index] %-14s 行数 %3d 首行缩进 %4d 行高 %3d 墨迹 (%d,%d)-(%d,%d) md5 %s\n",
                        sample.c_str(), fingerprint.line_count, fingerprint.first_indent_px,
                        fingerprint.line_height_px, fingerprint.ink_bbox[0], fingerprint.ink_bbox[1],
                        fingerprint.ink_bbox[2], fingerprint.ink_bbox[3], fingerprint.md5.c_str());
            ++written;
        }
        if (ec) {
            std::fprintf(stderr, "目录读取失败 %s: %s\n", index_dir, ec.message().c_str());
            return 3;
        }
        std::printf("golden-index: %d 个样本 → %s（跳过 %d）\n", written, golden_dir, skipped);
        return written > 0 ? 0 : 1;
    }

    // ---- 版式不变式通道：与落盘的 JSON golden 比对（或 --update 重录） ----
    if (golden_dir) {
        if (image_count != 1) return usage();
        golden::Image image;
        if (!golden::load_ppm(images[0], image)) {
            std::fprintf(stderr, "读不到图像: %s\n", images[0]);
            return 3;
        }
        std::string sample = sample_name ? std::string(sample_name) : std::string();
        if (sample.empty()) {
            const std::string path = images[0];
            const std::size_t slash = path.find_last_of("/\\");
            sample = (slash == std::string::npos) ? path : path.substr(slash + 1);
            const std::size_t dot = sample.find_last_of('.');
            if (dot != std::string::npos) sample = sample.substr(0, dot);
        }
        const std::string golden_path = std::string(golden_dir) + "/" + sample + ".json";
        const golden::LayoutGolden current = golden::layout_fingerprint(image, criteria, sample);
        if (update) {
            std::ofstream out(golden_path, std::ios::binary | std::ios::trunc);
            if (!out) {
                std::fprintf(stderr, "写不了基线: %s\n", golden_path.c_str());
                return 3;
            }
            out << golden::layout_json(current);
            std::printf("[golden-update] %s → %s（行数 %d 首行缩进 %d 行高 %d 墨迹 (%d,%d)-(%d,%d)）\n",
                        sample.c_str(), golden_path.c_str(), current.line_count, current.first_indent_px,
                        current.line_height_px, current.ink_bbox[0], current.ink_bbox[1],
                        current.ink_bbox[2], current.ink_bbox[3]);
            return 0;
        }
        std::ifstream in(golden_path, std::ios::binary);
        if (!in) {
            std::fprintf(stderr, "没有基线: %s（先跑 --update 生成）\n", golden_path.c_str());
            return 3;
        }
        std::ostringstream buffer;
        buffer << in.rdbuf();
        golden::LayoutGolden expected;
        std::string error;
        if (!golden::parse_layout_json(buffer.str(), expected, error)) {
            std::fprintf(stderr, "基线解析失败 %s: %s\n", golden_path.c_str(), error.c_str());
            return 3;
        }
        const golden::LayoutDiff diff = golden::compare_layout(expected, current, criteria);
        if (json) {
            std::printf("{\"sample\":\"%s\",\"equal\":%s,\"reasons\":[", sample.c_str(),
                        diff.equal ? "true" : "false");
            for (std::size_t i = 0; i < diff.reasons.size(); ++i)
                std::printf("%s\"%s\"", i ? "," : "", diff.reasons[i].c_str());
            std::printf("]}\n");
        } else if (!diff.equal) {
            std::printf("[golden-layout] %s  →  REGRESSION（版式不变式 %d 处不符）\n", sample.c_str(),
                        static_cast<int>(diff.reasons.size()));
            std::printf("  基线    行数 %d 首行缩进 %d 行高 %d 墨迹 (%d,%d)-(%d,%d) md5 %s\n",
                        expected.line_count, expected.first_indent_px, expected.line_height_px,
                        expected.ink_bbox[0], expected.ink_bbox[1], expected.ink_bbox[2],
                        expected.ink_bbox[3], expected.md5.c_str());
            std::printf("  当前    行数 %d 首行缩进 %d 行高 %d 墨迹 (%d,%d)-(%d,%d) md5 %s\n",
                        current.line_count, current.first_indent_px, current.line_height_px,
                        current.ink_bbox[0], current.ink_bbox[1], current.ink_bbox[2],
                        current.ink_bbox[3], current.md5.c_str());
            for (const std::string& reason : diff.reasons)
                std::printf("  判据    %s\n", reason.c_str());
        } else {
            std::printf("[golden-layout] %s  →  PASS（行数 %d 首行缩进 %d 行高 %d 墨迹 (%d,%d)-(%d,%d)）\n",
                        sample.c_str(), current.line_count, current.first_indent_px,
                        current.line_height_px, current.ink_bbox[0], current.ink_bbox[1],
                        current.ink_bbox[2], current.ink_bbox[3]);
        }
        if (!quiet)
            std::printf("golden: PASS=%d LAYOUT-CHANGE=0 REGRESSION=%d\n", diff.equal ? 1 : 0,
                        diff.equal ? 0 : 1);
        return diff.equal ? 0 : 1;
    }

    if (image_count != 2) return usage();

    golden::Image baseline, current;
    if (!golden::load_ppm(images[0], baseline)) {
        std::fprintf(stderr, "读不到图像: %s\n", images[0]);
        return 3;
    }
    if (!golden::load_ppm(images[1], current)) {
        std::fprintf(stderr, "读不到图像: %s\n", images[1]);
        return 3;
    }

    const golden::Report report = golden::compare(baseline, current, criteria);
    golden::Tally tally;
    tally.record(report);
    if (json) {
        std::printf("%s\n", golden::format_json(images[0], images[1], report, criteria).c_str());
    } else if (quiet) {
        std::printf("%s %s\n", report.verdict.label(), images[1]);
    } else {
        std::printf("%s", golden::format_text(images[0], images[1], report, criteria, max_lines).c_str());
    }
    std::printf("%s\n", tally.line().c_str());
    if (report.verdict.failed(criteria)) return 1;
    if (report.verdict.kind == golden::Verdict::LayoutChange) return 2;
    return 0;
}
