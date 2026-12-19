#pragma once
// StatsFormat.h —— 诊断输出的格式安全层（std-only，零依赖）。
//
// 背景：`sr_paint_stats.txt` 曾经用裸 std::fprintf 打一行 30 多个字段，格式化串与
// 实参个数错位（`%s` 吃掉了 read_ms），此后所有分段数值都是错的，而且没有人
// 能在编译期发现问题——只能靠肉眼数参数。
//
// 这里做两件事：
//   1) `format_arg_count()` 是 constexpr 的，可以在 static_assert 里对**字面量**
//      断言个数（见 tests/unit/test_stats_format.cpp）；
//   2) `stats_printf()` 在运行期核对「格式串转换符个数 == 实参个数」，不符就不写、
//      并在 stderr 报一行——宁可少一行诊断，也不写一行错位的假数据。
//      函数参数不是常量表达式（C++17/VS2019 无法在模板体里 static_assert 参数），
//      所以这一层只能做到运行期；常量那一层由单测覆盖。
//
// 用法：
//   stats::stats_printf(fp, "f=%d total=%.0f\n", frames, total_ms);

#include <cstddef>
#include <cstdio>

namespace stats {

constexpr bool is_conversion_char(char c) {
    switch (c) {
        case 'd': case 'i': case 'o': case 'u': case 'x': case 'X':
        case 'e': case 'E': case 'f': case 'F': case 'g': case 'G':
        case 'a': case 'A': case 'c': case 's': case 'p': case 'n':
            return true;
        default:
            return false;
    }
}

// 格式串里「会吃一个实参」的转换符个数（`%%` 不算）。
constexpr int format_arg_count(const char* format) {
    if (format == nullptr) return 0;
    int count = 0;
    for (const char* p = format; *p != '\0'; ++p) {
        if (*p != '%') continue;
        if (p[1] == '%') { ++p; continue; }
        ++p;
        // 跳过标志/宽度/精度/长度修饰，直到遇到转换符。
        while (*p != '\0' && !is_conversion_char(*p)) ++p;
        if (*p != '\0') ++count;
    }
    return count;
}

// 运行期核对个数的 fprintf：个数不符时不输出（避免错位数据），并在 stderr 报一次。
template <typename... Args>
void stats_printf(std::FILE* fp, const char* format, Args... args) {
    const int want = format_arg_count(format);
    const int got = static_cast<int>(sizeof...(Args));
    if (want != got) {
        static bool warned = false;
        if (!warned) {
            warned = true;
            std::fprintf(stderr,
                         "[stats] format/arg mismatch: format wants %d, got %d: %s\n",
                         want, got, format ? format : "(null)");
            std::fflush(stderr);
        }
        return;
    }
    if (fp) std::fprintf(fp, format, args...);
}

// SR_PAINT_STATS 实际使用的两行格式串。唯一副本：实现与单测都引用这里，改字段时不会出现「测试拿抄件、实现拿正本」的不同步。
constexpr char kPaintStatsFormat[] =
    "f=%d total=%.0f auto=%.0f dc=%.0f scene=%.0f bg=%.0f draw=%.0f "
    "read=%.0f copy=%llu strip=%llu present=%.0f band=%d "
    "text=%.0f/%lld img=%.0f/%lld tb=%.0f/%.0f mirror=%.2f "
    "dlock=%.2f dconv=%.2f dup=%.2f top=%.0f @%.1f\n";
// 文字绘制诊断行（SR_TEXT_STATS，与 f= 行同文件同帧）。回答「要不要治文字光栅」三问：
//   gly  = 字形位图混合耗时(ms) / 本帧字形数 / 缓存命中 / 缓存未命中 / 去重后字形数
//   px   = 实心像素数(alpha=255 直写) / 抗锯齿混合像素数(0<alpha<255)
// 两个派生量：每字形耗时 = gly.1 / gly.2；重复率 = 1 - gly.5 / gly.2。
constexpr char kTextDrawFormat[] =
    "X gly=%.3f/%lld/%lld/%lld/%lld px=%lld/%lld\n";
constexpr char kPaintGeometryFormat[] =
    "G cw=%d ch=%d lw=%d z=%.2f ox=%.1f dh=%.1f sy=%.1f of=%d clamped=%d\n";

// 顶层绘制（paint_toplevel）分段行：账号 kind/direct/gap + 四段耗时，单位 µs。
//   kind=1 开机首帧；kind=2 跳转帧（由 App 侧 mark_jump_frame 标记）；0 普通帧
//   direct=1 表示该帧走了「直写落屏」快通道（连续滚动条带帧）
//   gap 与本帧的间隔（ms），用来把「滚动中」与「空闲帧」分开统计
//   walk = tree 减去各子窗 paint 事件累计 = 子窗遍历/裁剪/背景的纯框架开销
//   nodes = 本帧实际参与绘制的子窗节点数（被脏区裁掉的不计）
//   wpn   = walk / nodes，每节点平均框架开销（µs）；nodes=0 时记 0
constexpr char kTopPaintFormat[] =
    "T kind=%d direct=%d gap=%.1f setup=%.0f bg=%.0f tree=%.0f conv=%.0f up=%.0f walk=%.0f "
    "nodes=%d wpn=%.2f total=%.0f fill=%.0f\n";

} // namespace stats
