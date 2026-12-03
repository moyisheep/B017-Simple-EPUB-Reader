// ReadingGoals.h — F14：每日/每周阅读目标中性模型（纯标准库，双平台同源）。
//
// 目标秒数持久化在 settings.toml [goals]（AppSettings.goal_daily_sec /
// goal_weekly_sec）；本模块只负责「当前时长 → 进度/达成判定」与跨阈值边沿检测，
// 不接触 wx / sqlite / 文件。UI（统计面板/目标对话框）与宿主 tick 调用本模块。
#pragma once

#include <cstdint>
#include <string>

namespace reading_goals {

struct GoalSettings {
    int dailySec = 0;    // 每日目标秒数；0 = 未设置/关闭
    int weeklySec = 0;   // 每周目标秒数；0 = 未设置/关闭
};

struct GoalProgress {
    int64_t todaySec = 0;
    int64_t weekSec = 0;
    int     dailyPct = 0;    // 0..100（目标为 0 时记 0）
    int     weeklyPct = 0;
    bool    dailyMet = false;
    bool    weeklyMet = false;
};

// 由今日/本周已读秒数与目标设置计算进度（百分比钳制 0..100，达成判定 >= 目标）。
GoalProgress evaluate(int64_t todaySec, int64_t weekSec, const GoalSettings& g);

// 跨阈值边沿检测：上一次今日秒数未达标、本次达标 → true（用于只提示一次）。
// 目标 <= 0 时恒 false。
bool crossed_daily(int64_t prevTodaySec, int64_t nowTodaySec, int dailyGoalSec);
bool crossed_weekly(int64_t prevWeekSec, int64_t nowWeekSec, int weeklyGoalSec);

// 秒 → 天/时/分分解（sec<=0 全零）。本模块保持语言无关：单位文案由 UI 层
// 用 lang key 拼接（见 goals.unit.*），模型层不产出任何自然语言。
struct GoalSpan {
    int days = 0;
    int hours = 0;
    int minutes = 0;
};
GoalSpan decompose_goal(int sec);

// 百分比文案（如 "67%"）；目标关闭时返回空串。
std::string pct_text(int pct);

} // namespace reading_goals
