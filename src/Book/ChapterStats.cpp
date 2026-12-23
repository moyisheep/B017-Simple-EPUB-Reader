// ChapterStats.cpp — F14：章节时长聚合实现（见 ChapterStats.h）。
#include "ChapterStats.h"

#include "SqliteDb.h"

#include <algorithm>
#include <cstdint>
#include <ctime>
#include <map>
#include <string>
#include <vector>

namespace chapter_stats {

namespace {

constexpr int64_t US = 1'000'000;

// 可移植本地时间（MSVC localtime_s / POSIX localtime_r）。
bool local_time(const std::time_t* t, std::tm* out)
{
#if defined(_WIN32)
    return localtime_s(out, t) == 0;
#else
    return localtime_r(t, out) != nullptr;
#endif
}

// 本地零点的 Unix 微秒时间戳（失败返回 -1）。
int64_t local_midnight_us()
{
    const std::time_t now = std::time(nullptr);
    std::tm ltm {};
    if (!local_time(&now, &ltm)) return -1;
    ltm.tm_hour = 0; ltm.tm_min = 0; ltm.tm_sec = 0;
    const std::time_t base = std::mktime(&ltm);
    if (base < 0) return -1;
    return static_cast<int64_t>(base) * US;
}

} // namespace

std::vector<ChapterDuration> aggregate(const std::vector<Fragment>& frags)
{
    struct Key { int spine; std::string title; bool operator<(const Key& o) const {
        if (spine != o.spine) return spine < o.spine; return title < o.title; } };
    std::map<Key, ChapterDuration> merged;
    for (const Fragment& f : frags) {
        Key k{ f.spineId, f.title };
        ChapterDuration& c = merged[k];
        c.spineId = f.spineId;
        c.title = f.title;
        c.us += std::max<int64_t>(0, f.durationUs);
        c.fragments += 1;
    }
    std::vector<ChapterDuration> out;
    out.reserve(merged.size());
    for (auto& [k, c] : merged) {
        c.sec = (c.us + US / 2) / US;
        out.push_back(std::move(c));
    }
    std::sort(out.begin(), out.end(), [](const ChapterDuration& a, const ChapterDuration& b) {
        if (a.us != b.us) return a.us > b.us;
        return a.spineId < b.spineId;
    });
    return out;
}

std::vector<ChapterDuration> load_for_book(const std::string& dir8, const std::string& bookPath)
{
    std::vector<ChapterDuration> out;
    if (dir8.empty() || bookPath.empty()) return out;

    // 1) Books.db：活书路径 → books.id（Time.db.book_id 引用它）。
    int64_t bookId = -1;
    {
        srutil::SqliteDb books;
        srutil::SqliteStmt st;
        if (books.open_readonly(dir8 + "Books.db") &&
            st.prepare(books.get(), "SELECT id FROM books WHERE path = ? LIMIT 1;")) {
            st.bind_text(1, bookPath);
            if (st.step() == SQLITE_ROW) bookId = st.col_int64(0);
        }
    }

    // 2) Time.db：活书按 book_id，孤儿按 snap_path；分组聚合章节时长。
    srutil::SqliteDb db;
    if (!db.open_readonly(dir8 + "Time.db")) return out;

    srutil::SqliteStmt st;
    const char* sql =
        "SELECT spine_id, current_chapter, SUM(duration), COUNT(*) "
        "FROM reading_time WHERE book_id = ? OR snap_path = ? "
        "GROUP BY spine_id, current_chapter ORDER BY SUM(duration) DESC;";
    if (st.prepare(db.get(), sql)) {
        st.bind_int64(1, bookId);
        st.bind_text(2, bookPath);
        while (st.step() == SQLITE_ROW) {
            ChapterDuration c;
            c.spineId = st.col_int(0);
            c.title = st.col_text(1);
            c.us = st.col_int64(2);
            c.fragments = st.col_int64(3);
            c.sec = (c.us + US / 2) / US;
            out.push_back(std::move(c));
        }
    }
    return out;
}

int64_t book_epoch(const std::string& dir8, const std::string& bookPath)
{
    if (dir8.empty() || bookPath.empty()) return -1;

    int64_t bookId = -1;
    {
        srutil::SqliteDb books;
        srutil::SqliteStmt st;
        if (books.open_readonly(dir8 + "Books.db") &&
            st.prepare(books.get(), "SELECT id FROM books WHERE path = ? LIMIT 1;")) {
            st.bind_text(1, bookPath);
            if (st.step() == SQLITE_ROW) bookId = st.col_int64(0);
        }
    }

    srutil::SqliteDb db;
    if (!db.open_readonly(dir8 + "Time.db")) return -1;
    srutil::SqliteStmt st;
    if (!st.prepare(db.get(),
            "SELECT COALESCE(MAX(id),0) FROM reading_time WHERE book_id = ? OR snap_path = ?;"))
        return -1;
    st.bind_int64(1, bookId);
    st.bind_text(2, bookPath);
    if (st.step() != SQLITE_ROW) return -1;
    return st.col_int64(0);
}

namespace {

// 本地周一零点的 Unix 微秒（tm_wday: 0=周日 … 1=周一）。
int64_t local_week_start_us()
{
    const std::time_t now = std::time(nullptr);
    std::tm ltm {};
    if (!local_time(&now, &ltm)) return -1;
    ltm.tm_hour = 0; ltm.tm_min = 0; ltm.tm_sec = 0;
    // 回退到本周一：周日 wday=0 时回退 6 天，其余回退 wday-1 天。
    const int back = (ltm.tm_wday == 0) ? 6 : (ltm.tm_wday - 1);
    ltm.tm_mday -= back;
    const std::time_t base = std::mktime(&ltm);
    if (base < 0) return -1;
    return static_cast<int64_t>(base) * US;
}

int64_t sum_since(const std::string& dir8, int64_t sinceUs)
{
    if (dir8.empty() || sinceUs < 0) return 0;
    srutil::SqliteDb db;
    if (!db.open_readonly(dir8 + "Time.db")) return 0;
    int64_t totalUs = 0;
    srutil::SqliteStmt st;
    // end_time >= 起点（跨天碎片按 end_time 归属，近似口径）。
    if (st.prepare(db.get(),
            "SELECT COALESCE(SUM(duration),0) FROM reading_time WHERE end_time >= ?;")) {
        st.bind_int64(1, sinceUs);
        if (st.step() == SQLITE_ROW) totalUs = st.col_int64(0);
    }
    return (totalUs + US / 2) / US;
}

} // namespace

int64_t today_seconds(const std::string& dir8)
{
    return sum_since(dir8, local_midnight_us());
}

int64_t week_seconds(const std::string& dir8)
{
    return sum_since(dir8, local_week_start_us());
}

} // namespace chapter_stats
