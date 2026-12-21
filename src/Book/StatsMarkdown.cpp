// StatsMarkdown.cpp — F13：阅读统计 Markdown 导出拼装（见 StatsMarkdown.h 口径）。
#include "StatsMarkdown.h"

#include <cstdio>
#include <sstream>
#include <string>

namespace stats_markdown {

std::string escape_cell(const std::string& raw)
{
    std::string out;
    out.reserve(raw.size());
    for (char c : raw) {
        switch (c) {
        case '|':  out += "\\|"; break;
        case '\r': break;                       // 回车直接丢弃
        case '\n': out += "<br>"; break;        // 表格内换行用 <br>
        default:   out.push_back(c); break;
        }
    }
    return out;
}

namespace {

std::string i64(int64_t v)
{
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(v));
    return buf;
}

// 秒 → 人话时长（与宿主 stats_fmt_duration 同口径的中性实现，避免依赖 wx/i18n）。
std::string fmt_duration(int64_t sec)
{
    if (sec <= 0) return "0 分钟";
    const int64_t dd = sec / 86400;
    const int64_t hh = (sec % 86400) / 3600;
    const int64_t mm = (sec % 3600) / 60;
    const int64_t ss = sec % 60;
    char buf[96]{};
    if (dd > 0)      std::snprintf(buf, sizeof(buf), "%lld 天 %lld 小时",
                                   static_cast<long long>(dd), static_cast<long long>(hh));
    else if (hh > 0) std::snprintf(buf, sizeof(buf), "%lld 小时 %lld 分钟",
                                   static_cast<long long>(hh), static_cast<long long>(mm));
    else if (mm > 0) std::snprintf(buf, sizeof(buf), "%lld 分钟 %lld 秒",
                                   static_cast<long long>(mm), static_cast<long long>(ss));
    else             std::snprintf(buf, sizeof(buf), "%lld 秒", static_cast<long long>(ss));
    return buf;
}

void append_table_header(std::ostream& out, const std::vector<std::string>& cols)
{
    out << "|";
    for (const auto& c : cols) out << " " << escape_cell(c) << " |";
    out << "\n|";
    for (size_t i = 0; i < cols.size(); ++i) out << " --- |";
    out << "\n";
}

void append_table_row(std::ostream& out, const std::vector<std::string>& cols)
{
    out << "|";
    for (const auto& c : cols) out << " " << escape_cell(c) << " |";
    out << "\n";
}

} // namespace

std::string build_report(const stats_csv::Report& r)
{
    std::ostringstream out;

    out << "# SimpleReader 阅读统计\n\n";
    out << "- 生成时间：" << escape_cell(r.generatedAt) << "\n";
    out << "- 累计阅读：**" << fmt_duration(r.totalSec) << "**\n";
    out << "- 今日阅读：**" << fmt_duration(r.todaySec) << "**\n";
    out << "- 近 7 天阅读：**" << fmt_duration(r.last7Sec) << "**\n";
    out << "- 近 30 天阅读：**" << fmt_duration(r.last30Sec) << "**\n\n";

    // ---- 总览表 ----
    out << "## 总览\n\n";
    append_table_header(out, {"指标", "数值"});
    append_table_row(out, {"累计时长", fmt_duration(r.totalSec) + "（" + i64(r.totalSec) + " 秒）"});
    append_table_row(out, {"今日时长", fmt_duration(r.todaySec) + "（" + i64(r.todaySec) + " 秒）"});
    append_table_row(out, {"近 7 天", fmt_duration(r.last7Sec) + "（" + i64(r.last7Sec) + " 秒）"});
    append_table_row(out, {"近 30 天", fmt_duration(r.last30Sec) + "（" + i64(r.last30Sec) + " 秒）"});
    append_table_row(out, {"连续阅读天数", i64(r.streak) + " 天"});
    append_table_row(out, {"在架书目数", i64(r.bookCount) + " 本"});
    append_table_row(out, {"近 7 日活跃天数", i64(r.activeDays) + " 天"});
    append_table_row(out, {"日均时长（活跃日）", fmt_duration(r.dayAvgSec)});
    append_table_row(out, {"最长单次阅读", fmt_duration(r.longestSessionSec)});
    if (r.speedCpm >= 0.0) {
        char sp[32]{};
        std::snprintf(sp, sizeof(sp), "%.1f 字/分", r.speedCpm);
        append_table_row(out, {"平均读速", std::string(sp)});
    } else {
        append_table_row(out, {"平均读速", r.speedNote.empty() ? "—" : r.speedNote});
    }
    out << "\n";

    // ---- 书目表（占比按总阅读时长折算；总时长为 0 时记 0）----
    out << "## 书目明细\n\n";
    append_table_header(out, {"排名", "书名", "作者", "开书次数", "总字数",
                              "累计时长", "占比", "会话段数", "均单次时长", "最后阅读", "路径"});
    for (size_t i = 0; i < r.books.size(); ++i) {
        const stats_csv::BookRow& b = r.books[i];
        int share = 0;
        if (r.totalSec > 0)
            share = static_cast<int>(b.totalSec * 100.0 / r.totalSec + 0.5);
        append_table_row(out, {
            i64(static_cast<int64_t>(i + 1)),
            b.title, b.author,
            i64(b.openCount), i64(b.totalWords),
            fmt_duration(b.totalSec) + "（" + i64(b.totalSec) + " 秒）",
            i64(share) + "%",
            i64(b.sessions),
            fmt_duration(b.avgSessionSec),
            b.lastRead, b.path });
    }
    if (r.books.empty()) out << "| （暂无书目记录） | | | | | | | | | | |\n";
    out << "\n";

    // ---- 近 7 日表 ----
    out << "## 近 7 日阅读\n\n";
    append_table_header(out, {"日期", "阅读时长"});
    for (const stats_csv::DayRow& d : r.days)
        append_table_row(out, {d.date, fmt_duration(d.sec) + "（" + i64(d.sec) + " 秒）"});
    out << "\n";

    return out.str();
}

} // namespace stats_markdown
