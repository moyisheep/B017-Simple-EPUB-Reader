// StatsModel.cpp — 阅读统计中性数据面实现（见 StatsModel.h 口径说明）。
#include "StatsModel.h"

#include <sqlite3.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace stats_model {
namespace {

constexpr int64_t US = 1'000'000;
// 会话切分阈值：同一本书相邻片段间隔超过 30 分钟视为新会话（近似口径）。
constexpr int64_t SESSION_GAP_US = 30 * 60 * US;

int64_t now_us()
{
    using namespace std::chrono;
    return duration_cast<microseconds>(system_clock::now().time_since_epoch()).count();
}

bool localtime_port(std::time_t t, std::tm& out)
{
    std::tm* p = std::localtime(&t);
    if (!p) return false;
    out = *p;
    return true;
}

// 本地日序号：本地零点 epoch 秒 +43200 吸附到天中点，避免 DST 半天抖动。
int64_t local_day_num(int64_t us)
{
    const std::time_t secs = static_cast<std::time_t>(us / US);
    std::tm ltm {};
    if (!localtime_port(secs, ltm)) return 0;
    std::tm md = ltm;
    md.tm_hour = 0; md.tm_min = 0; md.tm_sec = 0;
    const std::time_t base = std::mktime(&md);
    if (base < 0) return 0;
    return (static_cast<int64_t>(base) + 43200) / 86400;
}

int64_t next_day_start_us(int64_t us)
{
    const std::time_t secs = static_cast<std::time_t>(us / US);
    std::tm ltm {};
    if (!localtime_port(secs, ltm)) return -1;
    std::tm md = ltm;
    md.tm_hour = 0; md.tm_min = 0; md.tm_sec = 0;
    md.tm_mday += 1;
    const std::time_t next = std::mktime(&md);
    if (next < 0) return -1;
    return static_cast<int64_t>(next) * US;
}

// 跨午夜片段按本地日切分累加（时长按区间长度比例摊到各天）。
void split_days(int64_t startUs, int64_t endUs, int64_t durUs,
                std::map<int64_t, double>& out)
{
    if (durUs <= 0) return;
    if (endUs < startUs) { const int64_t t = startUs; startUs = endUs; endUs = t; }
    if (endUs <= startUs) { out[local_day_num(startUs)] += static_cast<double>(durUs); return; }
    const double scale = static_cast<double>(durUs) / static_cast<double>(endUs - startUs);
    int64_t cursor = startUs;
    for (int guard = 0; guard < 60; ++guard) {
        const int64_t dayNum = local_day_num(cursor);
        const int64_t dayUs = next_day_start_us(cursor);
        if (dayUs <= cursor) { out[dayNum] += static_cast<double>(durUs); return; }
        const int64_t segEnd = endUs < dayUs ? endUs : dayUs;
        out[dayNum] += static_cast<double>(segEnd - cursor) * scale;
        if (segEnd >= endUs) return;
        cursor = dayUs;
    }
    out[local_day_num(cursor)] += static_cast<double>(endUs - cursor) * scale;
}

std::string col_text(sqlite3_stmt* s, int i)
{
    const char* p = reinterpret_cast<const char*>(sqlite3_column_text(s, i));
    return p ? std::string(p, sqlite3_column_bytes(s, i)) : std::string();
}

struct BookRow {
    std::string path, title, author;
    int     openCount = 0;
    int     totalWords = 0;
    int64_t lastOpenUs = 0;
    int64_t cachedTotalSec = 0;
};

struct Seg { int64_t start = 0, end = 0, dur = 0; };

struct Group {
    std::string key, path, title, author;
    bool    orphan = false;
    int64_t fragUs = 0;
    int64_t maxEnd = 0;
    std::vector<Seg> segs;
};

// 只读库文件签名：大小 + 修改时间 + SQLite 头部 32 字节（含偏移 24 的
// 文件变更计数器）。任一变化即重扫，未变化直接复用上次聚合结果。
std::string db_file_sig(const std::string& path)
{
    std::error_code ec;
    const auto fp = std::filesystem::u8path(path);
    const auto sz = std::filesystem::file_size(fp, ec);
    if (ec) return "missing";
    const auto mt = std::filesystem::last_write_time(fp, ec);
    std::string sig = std::to_string(static_cast<unsigned long long>(sz)) + ":";
    sig += ec ? "0" : std::to_string(static_cast<long long>(mt.time_since_epoch().count()));
    sig += ":";
    std::ifstream in(fp, std::ios::binary);
    char hdr[32] = {};
    if (in.read(hdr, sizeof(hdr))) {
        static const char* const kHex = "0123456789abcdef";
        for (unsigned char c : hdr) {
            sig.push_back(kHex[c >> 4]);
            sig.push_back(kHex[c & 15]);
        }
    }
    return sig;
}

} // namespace

static Model load_uncached(const std::string& dir8)
{
    Model m;

    // 目录入参去尾部分隔符后统一补 '/'，避免拼成 “<dir>Books.db” 连体路径。
    std::string dir = dir8;
    while (!dir.empty() && (dir.back() == '/' || dir.back() == '\\')) dir.pop_back();
    dir += '/';

    // ---- Books.db（在册元数据；只读） ----
    std::map<int64_t, BookRow> booksById;
    {
        sqlite3* db = nullptr;
        if (sqlite3_open_v2((dir + "Books.db").c_str(), &db,
                            SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK) {
            m.booksOk = true;
            sqlite3_stmt* st = nullptr;
            if (sqlite3_prepare_v2(db,
                    "SELECT id, ifnull(path,''), ifnull(title,''), ifnull(author,''),"
                    "       ifnull(open_count,0), ifnull(total_words,0),"
                    "       ifnull(total_time_s,0), ifnull(last_open_us,0) "
                    "FROM books;",
                    -1, &st, nullptr) == SQLITE_OK) {
                while (sqlite3_step(st) == SQLITE_ROW) {
                    BookRow r;
                    const int64_t id = sqlite3_column_int64(st, 0);
                    r.path   = col_text(st, 1);
                    r.title  = col_text(st, 2);
                    r.author = col_text(st, 3);
                    r.openCount  = sqlite3_column_int(st, 4);
                    r.totalWords = sqlite3_column_int(st, 5);
                    r.cachedTotalSec = sqlite3_column_int64(st, 6);
                    r.lastOpenUs  = sqlite3_column_int64(st, 7);
                    booksById[id] = std::move(r);
                }
                sqlite3_finalize(st);
            }
            sqlite3_stmt* cnt = nullptr;
            if (sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM books;", -1, &cnt, nullptr) == SQLITE_OK &&
                sqlite3_step(cnt) == SQLITE_ROW) {
                m.bookCount = sqlite3_column_int(cnt, 0);
            }
            if (cnt) sqlite3_finalize(cnt);
            sqlite3_close(db);
        }
    }

    // ---- Time.db v2（时长事实源；只读） ----
    std::map<std::string, Group> groups;
    {
        sqlite3* db = nullptr;
        if (sqlite3_open_v2((dir + "Time.db").c_str(), &db,
                            SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK) {
            m.timeOk = true;
            sqlite3_stmt* st = nullptr;
            if (sqlite3_prepare_v2(db,
                    "SELECT book_id, snap_path, snap_title, snap_authors,"
                    "       spine_id, current_chapter, start_time, end_time, duration "
                    "FROM reading_time;",
                    -1, &st, nullptr) == SQLITE_OK) {
                while (sqlite3_step(st) == SQLITE_ROW) {
                    const int64_t bid = sqlite3_column_int64(st, 0);
                    const std::string snapPath  = col_text(st, 1);
                    const std::string snapTitle = col_text(st, 2);
                    const std::string snapAuthor= col_text(st, 3);
                    const int64_t s = sqlite3_column_int64(st, 6);
                    const int64_t e = sqlite3_column_int64(st, 7);
                    int64_t dur = sqlite3_column_int64(st, 8);
                    if (dur <= 0 && e > s) dur = e - s;
                    if (dur <= 0) continue;

                    Group g;
                    if (bid > 0) {
                        const auto it = booksById.find(bid);
                        if (it != booksById.end()) {
                            g.key    = it->second.path;
                            g.path   = it->second.path;
                            g.title  = it->second.title;
                            g.author = it->second.author;
                            g.orphan = false;
                        } else {
                            // book_id 指向已失效行（册册重建/删行）：按失联孤儿处理。
                            g.key = "book:" + std::to_string(bid);
                            g.orphan = true;
                            g.path   = snapPath;
                            g.title  = snapTitle;
                            g.author = snapAuthor;
                        }
                    } else {
                        g.key    = snapPath;
                        g.path   = snapPath;
                        g.title  = snapTitle;
                        g.author = snapAuthor;
                        g.orphan = true;
                    }

                    Group& gr = groups[g.key];
                    if (gr.key.empty()) gr = std::move(g);
                    gr.fragUs += dur;
                    gr.maxEnd = std::max(gr.maxEnd, e);
                    gr.segs.push_back(Seg{s, e, dur});

                    split_days(s, e, dur, m.perDayUs);
                    const std::time_t secs = static_cast<std::time_t>(s / US);
                    std::tm ltm {};
                    if (localtime_port(secs, ltm))
                        m.hourUs[ltm.tm_hour] += dur;
                }
                sqlite3_finalize(st);
            }
            sqlite3_close(db);
        }
    }

    // ---- 近 7 日 / 今天 / 本月 / 30 天趋势 ----
    const std::time_t nowSec = static_cast<std::time_t>(now_us() / US);
    std::tm nowLt {};
    const bool hasNow = localtime_port(nowSec, nowLt);
    if (hasNow) {
        for (int i = 0; i < 7; ++i) {
            std::tm dt = nowLt;
            dt.tm_hour = 12; dt.tm_min = 0; dt.tm_sec = 0;
            dt.tm_mday -= (6 - i);
            const std::time_t t = std::mktime(&dt);
            m.day7Num[i] = t >= 0 ? local_day_num(static_cast<int64_t>(t) * US) : 0;
            if (i == 6) {
                m.day7Label[i] = "stats.day.today";   // 键名由宿主翻译
            } else {
                char buf[16];
                std::snprintf(buf, sizeof(buf), "%02d/%02d", dt.tm_mon + 1, dt.tm_mday);
                m.day7Label[i] = buf;
            }
        }
    }
    const int64_t todayNum = m.day7Num[6];

    for (int i = 0; i < 7; ++i) {
        const auto it = m.perDayUs.find(m.day7Num[i]);
        m.day7Sec[i] = it == m.perDayUs.end() ? 0.0 : it->second / US;
    }
    for (double v : m.day7Sec) if (v > 0.0) { m.weekSec += static_cast<int64_t>(v + 0.5); ++m.activeDays; }
    m.dayAvgSec = m.activeDays > 0 ? m.weekSec / m.activeDays : 0;

    const auto todayIt = m.perDayUs.find(todayNum);
    m.todaySec = todayIt == m.perDayUs.end() ? 0 : static_cast<int64_t>(todayIt->second / US + 0.5);

    if (hasNow) {
        int64_t monthUs = 0;
        for (const auto& [dayNum, us] : m.perDayUs) {
            const std::time_t daySec = static_cast<std::time_t>(dayNum * 86400 - 43200);
            std::tm dl {};
            if (localtime_port(daySec, dl) &&
                dl.tm_year == nowLt.tm_year && dl.tm_mon == nowLt.tm_mon)
                monthUs += static_cast<int64_t>(us);
        }
        m.monthSec = static_cast<int64_t>(monthUs / US + 0.5);
    }

    // streak：今天未读则从昨天起算；连续有阅读日 +1。
    const auto has = [&](int64_t dayNum) {
        const auto it = m.perDayUs.find(dayNum);
        return it != m.perDayUs.end() && it->second > 0.0;
    };
    int64_t cur = -1;
    if (has(todayNum)) cur = todayNum;
    else if (has(todayNum - 1)) cur = todayNum - 1;
    while (cur > 0 && has(cur)) { ++m.streak; --cur; }

    for (int i = 29; i >= 0; --i) {
        const int64_t dayNum = todayNum - i;
        const auto it = m.perDayUs.find(dayNum);
        const int64_t us = it == m.perDayUs.end() ? 0 : static_cast<int64_t>(it->second);
        m.last30.push_back(DayBucket{dayNum, us});
    }
    for (const auto& [dayNum, us] : m.perDayUs)
        m.heatDays.push_back(DayBucket{dayNum, static_cast<int64_t>(us)});
    std::sort(m.heatDays.begin(), m.heatDays.end(),
              [](const DayBucket& a, const DayBucket& b) { return a.dayNum < b.dayNum; });

    // ---- 书目分组：碎片聚合 + 会话切分 ----
    std::set<std::string> usedKeys;
    for (auto& [key, gr] : groups) {
        BookStat b;
        b.key = gr.key;
        b.path = gr.path;
        b.title = gr.title;
        b.author = gr.author;
        b.orphan = gr.orphan;
        b.fragUs = gr.fragUs;
        b.totalSec = static_cast<int64_t>((gr.fragUs + 500000) / US);

        // 会话段切分（按开始时间排序；间隔 >30min 开新会话）。
        std::sort(gr.segs.begin(), gr.segs.end(),
                  [](const Seg& a, const Seg& b) { return a.start < b.start; });
        int sessions = 0;
        int64_t curUs = 0;
        int64_t prevEnd = -1;
        int64_t longest = 0;
        for (const auto& sg : gr.segs) {
            if (sessions == 0 || sg.start - prevEnd > SESSION_GAP_US) {
                ++sessions;
                curUs = 0;
            }
            curUs += sg.dur;
            if (curUs > longest) longest = curUs;
            prevEnd = std::max(prevEnd, sg.end);
        }
        b.sessionCount = sessions;
        b.longestSessionUs = longest;
        b.avgSessionSec = sessions > 0 ? b.totalSec / sessions : 0;
        b.lastOpenUs = gr.maxEnd;

        // 活书：补齐 Books.db 元数据与缓存累计值。
        if (!gr.orphan) {
            for (const auto& [id, row] : booksById) {
                if (row.path == gr.key) {
                    b.openCount = row.openCount;
                    b.totalWords = row.totalWords;
                    b.cachedTotalSec = row.cachedTotalSec;
                    if (row.lastOpenUs > 0) b.lastOpenUs = row.lastOpenUs;
                    if (b.title.empty()) b.title = row.title;
                    if (b.author.empty()) b.author = row.author;
                    break;
                }
            }
        }
        m.longestSessionUs = std::max(m.longestSessionUs, longest);
        usedKeys.insert(b.key);
        m.books.push_back(std::move(b));
    }

    // 在册但零碎片的书（含刚开书尚未 drain 的记录）：以缓存值兜底入列。
    for (const auto& [id, row] : booksById) {
        if (usedKeys.count(row.path)) continue;
        BookStat b;
        b.key = row.path;
        b.path = row.path;
        b.title = row.title;
        b.author = row.author;
        b.openCount = row.openCount;
        b.totalWords = row.totalWords;
        b.cachedTotalSec = row.cachedTotalSec;
        b.totalSec = row.cachedTotalSec;
        b.lastOpenUs = row.lastOpenUs;
        m.books.push_back(std::move(b));
    }

    std::sort(m.books.begin(), m.books.end(), [](const BookStat& a, const BookStat& b) {
        if (a.fragUs != b.fragUs) return a.fragUs > b.fragUs;
        return a.title < b.title;
    });

    // 总时长：碎片事实源合计（含孤儿/失联）。
    int64_t totalUs = 0;
    for (const auto& b : m.books) totalUs += b.fragUs;
    m.totalSec = static_cast<int64_t>((totalUs + 500000) / US);

    return m;
}

Model load(const std::string& dir8)
{
    std::string dir = dir8;
    while (!dir.empty() && (dir.back() == '/' || dir.back() == '\\')) dir.pop_back();
    dir += '/';
    const std::string sig = db_file_sig(dir + "Books.db") + "|" + db_file_sig(dir + "Time.db");

    static std::mutex mtx;
    static bool cached_valid = false;
    static std::string cached_sig;
    static Model cached_model;
    std::lock_guard<std::mutex> lk(mtx);
    if (cached_valid && cached_sig == sig) return cached_model;
    Model m = load_uncached(dir8);
    cached_model = m;
    cached_sig = sig;
    cached_valid = true;
    return m;
}

} // namespace stats_model
