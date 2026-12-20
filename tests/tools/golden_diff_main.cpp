// golden_diff —— 像素回归两层判据的命令行入口（SIMP-27）
//
// 用法：
//   golden_diff <基准.ppm> <当前.ppm> [选项]
//     --criteria <path>   判据配置（默认 SR_GOLDEN_CRITERIA > 编译期目录 > tests/golden/criteria.ini）
//     --json              输出 JSON（集成线聚合用）
//     --max-lines <n>     文本报告里行级清单最多几条（默认 12）
//     --fingerprint <img> 只打印该图的结构指纹（不含比对），用于给报告留证据
//     --quiet             只输出判定行
//
// 退出码：0 PASS；1 REGRESSION（或严格模式下 LayoutChange）；2 LAYOUT-CHANGE（版式变化，
//         默认只报不拦，但脚本必须能与 PASS 区分开）；3 用法/IO 错误。
// 无论走哪个码，末行都会打印 golden: PASS=n LAYOUT-CHANGE=n REGRESSION=n 便于批处理汇总。
#include "../support/golden_diff.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {

int usage() {
    std::fprintf(stderr,
                 "用法: golden_diff <基准.ppm> <当前.ppm> [--criteria <path>] [--json] "
                 "[--max-lines <n>] [--quiet]\n"
                 "      golden_diff --fingerprint <image.ppm> [--criteria <path>]\n"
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
