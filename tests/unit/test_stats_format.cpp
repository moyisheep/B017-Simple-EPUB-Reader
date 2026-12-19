// StatsFormat 单测：诊断输出「格式串转换符个数」必须能被精确数出来。
//
// 这条测试守的是 SR_PAINT_STATS 那类多字段输出的正确性：曾经有一次格式串与
// 实参个数错位（%s 吃掉了 read_ms），之后所有分段耗时都是错的且没人发现。
// 这里对**仓库里真实使用的格式串**做 constexpr 断言，改字段时若忘了同步实参，
// 编译期就会失败。

#include "StatsFormat.h"

#include <cstdio>
#include <string>

namespace {

int failures = 0;

void expect(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL %s\n", what);
        ++failures;
    }
}

void expect_count(int got, int want, const char* what) {
    if (got != want) {
        std::printf("FAIL %s: want %d got %d\n", what, want, got);
        ++failures;
    }
}

// 编译期断言：直接引用实现侧使用的同一个常量（不是抄件），改字段忘同步实参就编不过。
static_assert(stats::format_arg_count(stats::kPaintStatsFormat) == 24,
              "SR_PAINT_STATS 分段行的字段数变了：同步实参");
static_assert(stats::format_arg_count(stats::kPaintGeometryFormat) == 9,
              "几何行的字段数变了：同步实参");

static_assert(stats::format_arg_count(stats::kTopPaintFormat) == 13,
              "顶层绘制分段行的字段数变了：同步实参");
static_assert(stats::format_arg_count(stats::kTextDrawFormat) == 7,
              "文字绘制诊断行的字段数变了：同步实参");
static_assert(stats::format_arg_count("plain text") == 0, "无转换符应为 0");
static_assert(stats::format_arg_count("100%% done") == 0, "%% 不吃实参");
static_assert(stats::format_arg_count("%s|%d|%u") == 3, "普通三参");
static_assert(stats::format_arg_count("%-8.3f%+05d") == 2, "标志/宽度/精度");
static_assert(stats::format_arg_count("%zu %hhd %jd") == 3, "长度修饰符");
static_assert(stats::format_arg_count(nullptr) == 0, "空串安全");

// 运行期：stats_printf 个数不符时必须不输出（宁可少一行，也不写错位数据）。
void test_mismatch_is_dropped() {
    const std::string path = "test_stats_format_tmp.txt";
    std::FILE* fp = std::fopen(path.c_str(), "wb");
    if (!fp) { expect(false, "open tmp"); return; }
    stats::stats_printf(fp, "a=%d b=%d\n", 1);          // 少给一个实参
    stats::stats_printf(fp, "ok=%d\n", 7);              // 正确
    std::fclose(fp);
    std::FILE* rf = std::fopen(path.c_str(), "rb");
    std::string content;
    if (rf) {
        char buf[256];
        const std::size_t n = std::fread(buf, 1, sizeof(buf) - 1, rf);
        buf[n] = '\0';
        content = buf;
        std::fclose(rf);
    }
    std::remove(path.c_str());
    expect(content == "ok=7\n", "mismatch dropped, valid line kept");
}

} // namespace

int main() {
    expect_count(stats::format_arg_count("%d%d"), 2, "adjacent specifiers");
    expect_count(stats::format_arg_count(""), 0, "empty");
    test_mismatch_is_dropped();
    if (failures == 0) std::printf("stats_format: OK\n");
    return failures == 0 ? 0 : 1;
}
