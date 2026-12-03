// F14：每日/每周阅读目标模型回归（进度百分比、达成判定、跨阈值边沿、文案）。
#include "../App/ReadingGoals.h"

#include <cstdio>
#include <string>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

int main()
{
    using namespace reading_goals;

    // 每日目标 3600s：1800s → 50% 未达成；3600s → 100% 达成；超额钳制 100。
    GoalSettings g{3600, 7200};
    GoalProgress p = evaluate(1800, 3600, g);
    CHECK(p.dailyPct == 50);
    CHECK(!p.dailyMet);
    CHECK(p.weeklyPct == 50);
    CHECK(!p.weeklyMet);

    p = evaluate(3600, 7200, g);
    CHECK(p.dailyPct == 100);
    CHECK(p.dailyMet);
    CHECK(p.weeklyPct == 100);
    CHECK(p.weeklyMet);

    p = evaluate(99999, 99999, g);
    CHECK(p.dailyPct == 100);
    CHECK(p.weeklyPct == 100);

    // 目标关闭（0）时百分比为 0、不判定达成。
    GoalSettings off{0, 0};
    GoalProgress po = evaluate(100, 100, off);
    CHECK(po.dailyPct == 0 && po.weeklyPct == 0);
    CHECK(!po.dailyMet && !po.weeklyMet);

    // 跨阈值边沿：仅在「未达标 → 达标」当次为 true。
    CHECK(crossed_daily(3500, 3600, 3600));
    CHECK(!crossed_daily(3600, 4000, 3600));
    CHECK(!crossed_daily(100, 200, 3600));
    CHECK(!crossed_daily(100, 200, 0));
    CHECK(crossed_weekly(7199, 7200, 7200));
    CHECK(!crossed_weekly(7200, 8000, 7200));

    // 目标时长分解（模型层语言无关；单位由 UI 层 lang key 拼接）。
    {
        const GoalSpan z = decompose_goal(0);
        CHECK(z.days == 0 && z.hours == 0 && z.minutes == 0);
        const GoalSpan m30 = decompose_goal(1800);
        CHECK(m30.days == 0 && m30.hours == 0 && m30.minutes == 30);
        const GoalSpan h1 = decompose_goal(3600);
        CHECK(h1.days == 0 && h1.hours == 1 && h1.minutes == 0);
        const GoalSpan d1h1 = decompose_goal(86400 + 3600);
        CHECK(d1h1.days == 1 && d1h1.hours == 1 && d1h1.minutes == 0);
    }
    CHECK(pct_text(50) == "50%");
    CHECK(pct_text(150) == "100%");

    if (g_fail == 0) { std::printf("test_reading_goals: ALL PASS\n"); return 0; }
    std::printf("test_reading_goals: %d FAILURE(S)\n", g_fail);
    return 1;
}
