// StatsCsv.cpp — P5：阅读统计 CSV 导出拼装（见 StatsCsv.h 口径说明）。
#include "StatsCsv.h"

#include <cstdio>
#include <utility>

namespace stats_csv {

std::string escape_field(const std::string& raw)
{
    bool needQuote = false;
    for (const char c : raw) {
        if (c == ',' || c == '"' || c == '\r' || c == '\n') { needQuote = true; break; }
    }
    if (!needQuote) return raw;

    std::string out;
    out.reserve(raw.size() + 2);
    out.push_back('"');
    for (const char c : raw) {
        if (c == '"') out.push_back('"');
        out.push_back(c);
    }
    out.push_back('"');
    return out;
}

namespace {

void append_row(std::string& out, const std::vector<std::string>& cols)
{
    for (size_t i = 0; i < cols.size(); ++i) {
        if (i) out.push_back(',');
        out += escape_field(cols[i]);
    }
    out += "\r\n";
}

std::string i64(int64_t v)
{
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(v));
    return buf;
}

} // namespace

std::string build_report(const Report& r)
{
    std::string out;
    // UTF-8 BOM（Excel 识别编码）。
    out += "\xEF\xBB\xBF";

    // 导出元信息（# 注释行，不参与数据表头解析）。
    append_row(out, {"# SimpleReader reading statistics export"});
    append_row(out, {"# generated_at", r.generatedAt});

    // ---- 总览段 ----
    append_row(out, {"section", "overview"});
    append_row(out, {"metric", "value"});
    append_row(out, {"total_seconds", i64(r.totalSec)});
    append_row(out, {"today_seconds", i64(r.todaySec)});
    // 2026-12-20：week_seconds / month_seconds 改为滚动窗口的 last7 / last30。
    append_row(out, {"last7_seconds", i64(r.last7Sec)});
    append_row(out, {"last30_seconds", i64(r.last30Sec)});
    append_row(out, {"streak_days", i64(r.streak)});
    append_row(out, {"book_count", i64(r.bookCount)});
    append_row(out, {"active_days_last7", i64(r.activeDays)});
    append_row(out, {"daily_avg_seconds", i64(r.dayAvgSec)});
    append_row(out, {"longest_session_seconds", i64(r.longestSessionSec)});
    // 读速未知就留空：写 0 会被当成「读得极慢」，与界面「—」不一致。
    if (r.speedCpm >= 0.0) {
        char sp[32]{};
        std::snprintf(sp, sizeof(sp), "%.1f", r.speedCpm);
        append_row(out, {"speed_cpm", std::string(sp)});
    } else {
        append_row(out, {"speed_cpm", std::string()});
        if (!r.speedNote.empty()) append_row(out, {"speed_cpm_note", r.speedNote});
    }

    // ---- 书目段（占比按总阅读时长折算；总时长为 0 时记 0）----
    append_row(out, {"section", "books"});
    append_row(out, {"rank", "title", "author", "open_count", "total_words",
                     "total_seconds", "share_pct", "sessions", "avg_session_sec",
                     "last_read", "path"});
    for (size_t i = 0; i < r.books.size(); ++i) {
        const BookRow& b = r.books[i];
        int share = 0;
        if (r.totalSec > 0)
            share = static_cast<int>(b.totalSec * 100.0 / r.totalSec + 0.5);
        append_row(out, {
            i64(static_cast<int64_t>(i + 1)),
            b.title, b.author,
            i64(b.openCount), i64(b.totalWords),
            i64(b.totalSec), i64(share),
            i64(b.sessions), i64(b.avgSessionSec),
            b.lastRead, b.path });
    }

    // ---- 近 7 日分段 ----
    append_row(out, {"section", "days"});
    append_row(out, {"date", "seconds"});
    for (const DayRow& d : r.days)
        append_row(out, {d.date, i64(d.sec)});

    return out;
}

} // namespace stats_csv
