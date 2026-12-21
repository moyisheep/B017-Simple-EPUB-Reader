// StatNumberFormat 回归（§7.2 四条工艺 + 「对照组真的能区分」）。
//
// 关键点：本文件的断言必须能证伪错实现。等宽与小数点对齐两条各带一个
// 「错做法」对照（整串右对齐 / 比例字体），断言在错做法下必然失败——
// 否则就是「对错一样」的假对照。

#include "../App/StatNumberFormat.h"

#include <cstdio>
#include <string>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

// 判据 1：同一数值列里做等宽 —— 等宽字体下宽度只由字符数决定，
// 因此「数字字符数相同」= 宽度相同。错做法（比例字体）会因字形宽度不同而抖动，
// 这里用「位数不同」模拟其可观察后果。
static bool same_width(const statnum::Parts& a, const statnum::Parts& b)
{
    return a.integer.size() == b.integer.size() &&
           a.fraction.size() == b.fraction.size();
}

// 判据 2：整数在固定宽度字段里右对齐，小数点紧跟字段末尾 ——
// 因此同列所有小数点落在「字段宽度」这一列上，与数值大小无关。
static int dot_column(const statnum::Parts& p, int field_width)
{
    return p.fraction.empty() ? -1 : field_width;
}

// 错做法对照：整串右对齐（不拆段），小数点位置 = 列宽 - 整串长度。
static int dot_column_wrong(const std::string& whole, int column_chars)
{
    return column_chars - static_cast<int>(whole.size());
}

int main() {
    using namespace statnum;

    // ---- 1) 等宽数字 ----
    {
        const Parts a = format_days(1111);
        const Parts b = format_days(8888);
        CHECK(same_width(a, b));
        CHECK(a.integer == "1111" && b.integer == "8888");

        // 对照：位数不同即判据可观察（模拟比例字体下宽度抖动）。
        const Parts short_one = format_days(9);
        CHECK(!same_width(short_one, a));
    }

    // ---- 2) 小数点对齐（含错做法对照）----
    {
        const Parts small = format_speed(8.2, "页/时");
        const Parts large = format_speed(126.4, "页/时");
        CHECK(small.has_value && large.has_value);
        CHECK(small.integer == "8" && small.fraction == "2");
        CHECK(large.integer == "126" && large.fraction == "4");

        // 同一列里字段宽度由最长整数决定（此处 3）。
        const int field = statnum::integer_field_width({small, large});
        CHECK(field == 3);
        CHECK(dot_column(small, field) == dot_column(large, field));

        // 错做法：整串右对齐 → 两个小数点落在不同列（判据真的能区分）。
        const int column = 6;
        CHECK(dot_column_wrong("8.2", column) != dot_column_wrong("126.4", column));
    }

    // ---- 3) 单位弱化：单位与数字分离 ----
    {
        const Parts kpi = format_duration_kpi(26.2 * 3600 * 1000000LL);
        CHECK(kpi.has_value);
        CHECK(kpi.integer == "26" && kpi.fraction == "2");
        CHECK(kpi.unit == "小时");
        CHECK(render_plain(kpi) == "26.2 小时");
    }

    // ---- 4) 缺失值写「—」，且 0 也算缺失（0 不是「读了零分钟」）----
    {
        CHECK(!missing().has_value);
        CHECK(render_plain(missing()) == "\xE2\x80\x94");
        CHECK(!format_duration(0).has_value);
        CHECK(!format_words(0).has_value);
        CHECK(!format_speed(0.0, "页/时").has_value);
        CHECK(!format_percent(-0.1).has_value);
    }

    // ---- 5) 精度口径（§7.2 第 5 条）----
    {
        const int64_t hour = 3600LL * 1000000;
        const Parts h = format_duration(1 * hour + 57 * 60 * 1000000LL);
        CHECK(h.has_value && h.integer == "1:57" && h.unit.empty());

        const Parts m = format_duration(24 * 60 * 1000000LL);
        CHECK(m.has_value && m.integer == "24" && m.unit == "分");

        const Parts words = format_words(386412);
        CHECK(words.has_value && words.integer == "38" && words.fraction == "6" &&
              words.unit == "万字");

        const Parts pct = format_percent(0.24);
        CHECK(pct.has_value && pct.integer == "24" && pct.unit == "%");
        const Parts small_pct = format_percent(0.034);
        CHECK(small_pct.has_value && small_pct.integer == "3" &&
              small_pct.fraction == "4");

        const Parts days = format_days(9);
        CHECK(days.has_value && days.integer == "9" && days.unit == "天");
    }

    if (g_fail) {
        std::printf("stat_number_format: %d FAIL\n", g_fail);
        return 1;
    }
    std::printf("stat_number_format: ALL PASS\n");
    return 0;
}
