// StatNumberFormat.cpp — 见头文件说明（§7.2 精度表与缺失语义）。
#include "StatNumberFormat.h"

#include "../Core/Lang.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace statnum {
namespace {

constexpr int64_t kUsPerMinute = 60LL * 1000000;
constexpr int64_t kUsPerHour = 60LL * kUsPerMinute;

std::string one_decimal(double value)
{
    char buf[32]{};
    // 四舍五入到一位小数；-0.04 这类值不要输出 "-0.0"。
    const double rounded = std::round(value * 10.0) / 10.0;
    std::snprintf(buf, sizeof(buf), "%.1f", rounded == 0.0 ? 0.0 : rounded);
    return buf;
}

std::string integer_string(int64_t value)
{
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(value));
    return buf;
}

void split_decimal(const std::string& text, Parts& out)
{
    const std::size_t dot = text.find('.');
    if (dot == std::string::npos) {
        out.integer = text;
        out.fraction.clear();
    } else {
        out.integer = text.substr(0, dot);
        out.fraction = text.substr(dot + 1);
    }
}

} // namespace

Parts missing()
{
    return Parts{};
}

Parts format_duration(int64_t us)
{
    if (us <= 0) return missing();
    Parts out;
    out.has_value = true;
    if (us >= kUsPerHour) {
        const int64_t hours = us / kUsPerHour;
        const int64_t minutes = (us % kUsPerHour) / kUsPerMinute;
        char buf[32]{};
        std::snprintf(buf, sizeof(buf), "%lld:%02lld",
                      static_cast<long long>(hours), static_cast<long long>(minutes));
        out.integer = buf;      // h:mm 视为整数段（无小数）
        out.unit.clear();
        return out;
    }
    out.integer = integer_string(us / kUsPerMinute);
    out.unit = lang::tr_or("stats.chapter.unit.m", "分");
    return out;
}

Parts format_duration_kpi(int64_t us)
{
    if (us <= 0) return missing();
    Parts out;
    out.has_value = true;
    if (us >= kUsPerHour) {
        split_decimal(one_decimal(static_cast<double>(us) / static_cast<double>(kUsPerHour)), out);
        out.unit = lang::tr_or("stats.chapter.unit.h", "小时");
    } else {
        out.integer = integer_string(us / kUsPerMinute);
        out.unit = lang::tr_or("stats.chapter.unit.m", "分");
    }
    return out;
}

Parts format_percent(double ratio01)
{
    if (!(ratio01 >= 0.0)) return missing();   // NaN 也走这里
    Parts out;
    out.has_value = true;
    const double pct = ratio01 * 100.0;
    if (pct < 10.0) split_decimal(one_decimal(pct), out);
    else split_decimal(integer_string(static_cast<int64_t>(std::llround(pct))), out);
    out.unit = "%";
    return out;
}

Parts format_speed(double value, const char* unit)
{
    if (!(value > 0.0)) return missing();
    Parts out;
    out.has_value = true;
    split_decimal(one_decimal(value), out);
    out.unit = unit ? unit : "";
    return out;
}

Parts format_words(int64_t words)
{
    if (words <= 0) return missing();
    Parts out;
    out.has_value = true;
    if (words >= 10000) {
        split_decimal(one_decimal(static_cast<double>(words) / 10000.0), out);
        out.unit = lang::tr_or("stats.unit.words_10k", "万字");
    } else {
        out.integer = integer_string(words);
        out.unit = lang::tr_or("stats.book.words_unit", "字");
    }
    return out;
}

Parts format_days(int64_t days)
{
    if (days <= 0) return missing();
    Parts out;
    out.has_value = true;
    out.integer = integer_string(days);
    out.unit = lang::tr_or("stats.unit.day", "天");
    return out;
}

int integer_field_width(const std::vector<Parts>& column)
{
    int width = 1;
    for (const Parts& p : column)
        width = std::max(width, static_cast<int>(p.integer.size()));
    return width;
}

std::string render_plain(const Parts& parts)
{
    if (!parts.has_value) return "\xE2\x80\x94";   // —
    std::string out = parts.integer;
    if (!parts.fraction.empty()) out += "." + parts.fraction;
    if (!parts.unit.empty()) out += " " + parts.unit;
    return out;
}

} // namespace statnum
