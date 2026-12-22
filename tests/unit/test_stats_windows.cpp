// 统计窗口口径回归：近 7 天 / 近 30 天必须是**滚动窗口**，不是本地日历周/月。
//
// 背景（规范 §10.4）：日历月会让 1 号与 31 号给出同样好看的数，读者无法据此比较；
// 且界面按滚动窗口、导出按日历月会造成同一个名字两个数字。这里把口径钉死在一个纯函数上。

// 用相对用例自身位置的路径：这样跨树预检（prebuild 借别的构建树的 include）
// 也一定读到本树这份头文件，不会误读到旧副本。
#include "../../src/Book/StatsModel.h"

#include <cstdio>
#include <map>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

static constexpr double kHourUs = 3600.0 * 1000000.0;

int main()
{
    std::map<int64_t, double> perDay;
    const int64_t today = 20500;              // 任意日序号：窗口只看差值，与真实日期无关
    perDay[today] = 1 * kHourUs;              // 今天
    perDay[today - 6] = 2 * kHourUs;          // 第 7 天（窗口内边界）
    perDay[today - 7] = 4 * kHourUs;          // 第 8 天（7 天窗口外）
    perDay[today - 29] = 8 * kHourUs;         // 第 30 天（30 天窗口内边界）
    perDay[today - 30] = 16 * kHourUs;        // 第 31 天（30 天窗口外）

    // 近 7 天 = 今天 + 6 天前（含边界），不含 7 天前。
    const double w7 = stats_model::rolling_days_us(perDay, today, 7);
    CHECK(w7 == 3 * kHourUs);

    // 近 30 天 = 窗口内全部实际记录 = 今天(1) + 6 天前(2) + 7 天前(4) + 29 天前(8)
    // = 15 小时；只排除第 30 天前(16)。
    // 注：本条原先写 11（= 1+2+8），漏掉了「7 天窗口外但仍在 30 天窗口内」的第 8 天，
    // 那是把 7 天口径的排除项错当成 30 天口径的排除项——正是本用例要区分的那件事。
    const double w30 = stats_model::rolling_days_us(perDay, today, 30);
    CHECK(w30 == 15 * kHourUs);

    // 空数据不参与：窗口内没有任何记录时必须是 0，不是"沿用上次值"。
    CHECK(stats_model::rolling_days_us({}, today, 30) == 0.0);

    // 稀疏数据（中间断档）不补齐、不插值：只有实际存在的日。
    std::map<int64_t, double> sparse;
    sparse[today - 15] = 1 * kHourUs;
    CHECK(stats_model::rolling_days_us(sparse, today, 30) == 1 * kHourUs);
    CHECK(stats_model::rolling_days_us(sparse, today, 7) == 0.0);

    // 跨日历月：把 29 天前放在"上个月"也必须在窗口内——这是滚动窗口与日历月的分界。
    // 2026-03-10 减 29 天 = 2026-02-09（上一个月）；日历月口径会漏掉它。
    const int64_t mar10 = 20513;
    std::map<int64_t, double> cross;
    cross[mar10 - 29] = 5 * kHourUs;
    CHECK(stats_model::rolling_days_us(cross, mar10, 30) == 5 * kHourUs);

    if (g_fail == 0) std::printf("PASS stats_windows\n");
    return g_fail == 0 ? 0 : 1;
}
