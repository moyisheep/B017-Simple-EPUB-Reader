// ReadingGoals.cpp — F14：阅读目标进度/边沿检测实现（见 ReadingGoals.h）。
#include "ReadingGoals.h"

#include <algorithm>
#include <cstdio>

namespace reading_goals {

GoalProgress evaluate(int64_t todaySec, int64_t weekSec, const GoalSettings& g)
{
    GoalProgress p;
    p.todaySec = std::max<int64_t>(0, todaySec);
    p.weekSec  = std::max<int64_t>(0, weekSec);

    if (g.dailySec > 0) {
        p.dailyPct = static_cast<int>(std::clamp(p.todaySec * 100.0 / g.dailySec + 0.5, 0.0, 100.0));
        p.dailyMet = p.todaySec >= static_cast<int64_t>(g.dailySec);
    }
    if (g.weeklySec > 0) {
        p.weeklyPct = static_cast<int>(std::clamp(p.weekSec * 100.0 / g.weeklySec + 0.5, 0.0, 100.0));
        p.weeklyMet = p.weekSec >= static_cast<int64_t>(g.weeklySec);
    }
    return p;
}

bool crossed_daily(int64_t prevTodaySec, int64_t nowTodaySec, int dailyGoalSec)
{
    if (dailyGoalSec <= 0) return false;
    return prevTodaySec < static_cast<int64_t>(dailyGoalSec) &&
           nowTodaySec >= static_cast<int64_t>(dailyGoalSec);
}

bool crossed_weekly(int64_t prevWeekSec, int64_t nowWeekSec, int weeklyGoalSec)
{
    if (weeklyGoalSec <= 0) return false;
    return prevWeekSec < static_cast<int64_t>(weeklyGoalSec) &&
           nowWeekSec >= static_cast<int64_t>(weeklyGoalSec);
}

GoalSpan decompose_goal(int sec)
{
    GoalSpan s;
    if (sec <= 0) return s;
    const int64_t v = sec;
    s.days    = static_cast<int>(v / 86400);
    s.hours   = static_cast<int>((v % 86400) / 3600);
    s.minutes = static_cast<int>((v % 3600) / 60);
    return s;
}

std::string pct_text(int pct)
{
    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "%d%%", std::clamp(pct, 0, 100));
    return buf;
}

} // namespace reading_goals
