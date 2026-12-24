// DurationFormat.h — 「秒 → 人话时长」唯一实现（C26）。
//
// 宿主统计页（stats_fmt_duration）与 Markdown 导出（StatsMarkdown）共用这一份；
// 措辞全部来自语言表 stats.dur.*（见 Lang.h / assets/lang/*.lang），
// 代码里不写死任何语言的时长文案。纯标准库 + Lang，不碰 wx。
#pragma once

#include "Lang.h"

#include <cstdint>
#include <cstdio>
#include <string>

namespace duration_format {

// 语言表项：与 assets/lang/*.lang 的 stats.dur.* 五个键一一对应。
struct Words {
    const char* zero;       // stats.dur.zero
    const char* daysHours;  // stats.dur.days_hours  ("%lld 天 %lld 小时")
    const char* hoursMins;  // stats.dur.hours_mins  ("%lld 小时 %02lld 分")
    const char* minsSecs;   // stats.dur.mins_secs   ("%lld 分 %02lld 秒")
    const char* secs;       // stats.dur.secs        ("%lld 秒")
};

// 现行语言表对应的措辞（宿主与导出都走这里，保证两侧同源）。
inline Words from_lang()
{
    return Words{ lang::tr("stats.dur.zero"), lang::tr("stats.dur.days_hours"),
                  lang::tr("stats.dur.hours_mins"), lang::tr("stats.dur.mins_secs"),
                  lang::tr("stats.dur.secs") };
}

namespace detail {

inline std::string num(long long v)
{
    char b[32];
    std::snprintf(b, sizeof(b), "%lld", v);
    return b;
}

inline std::string pad2(long long v)
{
    char b[32];
    std::snprintf(b, sizeof(b), "%02lld", v);
    return b;
}

// 译文永不作 printf 格式串（CWE-134）：按出现顺序把已格式化的数值串替换进占位符。
inline std::string render(const char* tmpl, const std::string* vals, int n)
{
    auto is_fmt_char = [](char c) {
        return (c >= '0' && c <= '9') || c == '-' || c == '+' || c == ' ' ||
               c == '#' || c == '.' || c == 'h' || c == 'l' || c == 'L' ||
               c == '*' || c == 'j' || c == 'z' || c == 't' || c == 'q';
    };
    std::string out;
    int i = 0;
    for (const char* p = tmpl ? tmpl : ""; *p; ) {
        if (*p != '%') { out.push_back(*p++); continue; }
        if (p[1] == '%') { out.push_back('%'); p += 2; continue; }
        const char* q = p + 1;
        while (*q && is_fmt_char(*q)) ++q;
        if (*q && i < n) { out += vals[i++]; p = q + 1; }
        else { out.push_back(*p++); }
    }
    return out;
}

inline std::string render1(const char* tmpl, const std::string& a)
{
    return render(tmpl, &a, 1);
}

inline std::string render2(const char* tmpl, const std::string& a, const std::string& b)
{
    const std::string v[2] = { a, b };
    return render(tmpl, v, 2);
}

} // namespace detail

// sec 秒 → 人话时长：天/时/分/秒逐级，分与秒两位补零；<=0 用 zero 文案。
inline std::string format(int64_t sec, const Words& w)
{
    if (sec <= 0) return w.zero ? w.zero : "";
    const long long dd = static_cast<long long>(sec / 86400);
    const long long hh = static_cast<long long>((sec % 86400) / 3600);
    const long long mm = static_cast<long long>((sec % 3600) / 60);
    const long long ss = static_cast<long long>(sec % 60);
    if (dd > 0) return detail::render2(w.daysHours, detail::num(dd), detail::num(hh));
    if (hh > 0) return detail::render2(w.hoursMins, detail::num(hh), detail::pad2(mm));
    if (mm > 0) return detail::render2(w.minsSecs, detail::num(mm), detail::pad2(ss));
    return detail::render1(w.secs, detail::num(ss));
}

// 首页总时长的紧凑格式（原 HomepageTemplate::format_total_time）：只取最大的两个
// 单位、不补零；措辞来自 homepage.dur.*（"2 小时 15 分钟" / "2h 15m"）。
struct TotalTimeWords {
    const char* hoursMins;  // homepage.dur.hours_mins
    const char* minsSecs;   // homepage.dur.mins_secs
    const char* secs;       // homepage.dur.secs
};

inline TotalTimeWords total_time_from_lang()
{
    return TotalTimeWords{ lang::tr("homepage.dur.hours_mins"),
                           lang::tr("homepage.dur.mins_secs"),
                           lang::tr("homepage.dur.secs") };
}

inline std::string format_total_time(int64_t sec, const TotalTimeWords& w)
{
    if (sec < 0) sec = 0;
    const long long hh = static_cast<long long>(sec / 3600);
    const long long mm = static_cast<long long>((sec % 3600) / 60);
    const long long ss = static_cast<long long>(sec % 60);
    if (hh > 0) return detail::render2(w.hoursMins, detail::num(hh), detail::num(mm));
    if (mm > 0) return detail::render2(w.minsSecs, detail::num(mm), detail::num(ss));
    return detail::render1(w.secs, detail::num(ss));
}

} // namespace duration_format
