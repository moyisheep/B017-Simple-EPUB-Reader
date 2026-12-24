// StatNumberFormat.height — 统计页数字排版（SIMP-18 S6，按 docs/design/ui-style.md §7.2）。
//
// 纯函数：把「值」拆成绘图需要的四段——整数 / 小数 / 单位 / 是否有值。
// 为什么拆段而不是给一个字符串：设计要求「整数右对齐、小数点固定 0.55em、
// 小数左对齐、单位弱化」，四段各自定位才能做到，整串右对齐会让
// `8.2` 与 `126.4` 的小数点差三位（§7.2 工艺 2 的常见错法）。
//
// 缺失值为 has_value=false，调用方画「—」并按「不参与聚合」处理；
// 本模块永远不把缺失写成 0。
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace statnum {

struct Parts {
    bool        has_value = false;   // false → 显示「—」
    std::string integer;             // 整数部分（右对齐；可能含前导负号）
    std::string fraction;            // 小数部分（空 = 无小数位）
    std::string unit;                // 单位（小一圈 + 弱色），可空
};

// 时长：≥1 小时用 `h:mm`（fraction 为空，unit 为空）；<1 小时用「N 分」。
Parts format_duration(int64_t us);
// KPI 主数字：一位小数 + 中文单位（`26.2` + `小时` / `48` + `分`）。
Parts format_duration_kpi(int64_t us);
// 百分比：整数位；<10% 保留一位小数。
Parts format_percent(double ratio01);
// 速度：一位小数 + 单位。
Parts format_speed(double value, const char* unit);
// 字数：≥10000 换「万」，一位小数。
Parts format_words(int64_t words);
// 天数：整数 + 「天」。
Parts format_days(int64_t days);
// 缺失值（画「—」）。
Parts missing();

// 供测试/导出：拼回人读字符串（单位前补一个空格）。
std::string render_plain(const Parts& parts);

// 同一数值列里「整数部分」的固定宽度（最大整数位数）。绘制时整数在这个宽度里
// 右对齐，小数点紧跟在它后面，于是同列所有小数点落在同一条竖线上。
int integer_field_width(const std::vector<Parts>& column);

} // namespace statnum
