// StatsModel.cpp — 阅读统计中性数据面实现（见 StatsModel.h 口径说明）。
#include "StatsModel.h"

#include "DbSignature.h"
#include "SqliteDb.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace stats_model {

namespace {
std::atomic<int64_t> g_sqlCount{0};
}

int64_t sql_statement_count() { return g_sqlCount.load(std::memory_order_relaxed); }
void reset_sql_statement_count() { g_sqlCount.store(0, std::memory_order_relaxed); }
void note_sql_statement() { g_sqlCount.fetch_add(1, std::memory_order_relaxed); }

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

struct BookRow {
    std::string path, title, author;
    int     openCount = 0;
    int     totalWords = 0;
    int64_t firstOpenUs = 0;
    int64_t lastOpenUs = 0;
    int64_t cachedTotalSec = 0;
    // -1 = 未知（该列在库里还不存在）；0 是合法值（第一章 / 未知总章数另判）。
    int     lastSpine = -1;
    int     spineCount = -1;
    double  anchorRatio = -1.0;
};

struct Seg { int64_t start = 0, end = 0, dur = 0; };

struct Group {
    std::string key, path, title, author;
    bool    orphan = false;
    int64_t fragUs = 0;
    int64_t maxEnd = 0;
    std::vector<Seg> segs;
};

// 可选列探测：books 走「只追加」迁移（ALTER TABLE ADD COLUMN），旧库与测试夹具
// 可能还没有新列。硬引用不存在的列会让整条 SELECT 直接失败 —— 表现为 books 全空、
// 统计页/主页书单整片空白（SIMP-16 实测）。因此先问 PRAGMA，再决定 SQL 里带不带；
// 缺失列一律按「未知」(-1) 处理，绝不当 0（0 是「第一章」这类真实值）。
bool has_column(srutil::SqliteDb& db, const char* table, const char* column)
{
    std::string sql = std::string("PRAGMA table_info(") + table + ");";
    srutil::SqliteStmt st;
    note_sql_statement();
    if (!st.prepare(db.get(), sql.c_str())) return false;
    while (st.step() == SQLITE_ROW) {
        if (st.col_text(1) == column) return true;
    }
    return false;
}

} // namespace

// 窗口起点（本地 days 天前的零点，微秒）；days <= 0 返回 0 = 无下界。
int64_t window_start_us(int days)
{
    if (days <= 0) return 0;
    const std::time_t nowSec = static_cast<std::time_t>(now_us() / US);
    std::tm ltm {};
    if (!localtime_port(nowSec, ltm)) return 0;
    ltm.tm_hour = 0; ltm.tm_min = 0; ltm.tm_sec = 0;
    ltm.tm_mday -= (days - 1);
    const std::time_t start = std::mktime(&ltm);
    return start < 0 ? 0 : static_cast<int64_t>(start) * US;
}

static Model load_uncached(const std::string& dir8, int days)
{
    Model m;

    // 目录入参去尾部分隔符后统一补 '/'，避免拼成 “<dir>Books.db” 连体路径。
    std::string dir = dir8;
    while (!dir.empty() && (dir.back() == '/' || dir.back() == '\\')) dir.pop_back();
    dir += '/';

    // ---- Books.db（在册元数据；只读） ----
    std::map<int64_t, BookRow> booksById;
    {
        srutil::SqliteDb db;
        if (db.open_readonly(dir + "Books.db")) {
            m.booksOk = true;
            const bool hasLastSpine  = has_column(db, "books", "last_spine_id");
            const bool hasSpineCount = has_column(db, "books", "spine_count");
            const bool hasAnchorRatio = has_column(db, "books", "anchor_ratio");
            std::string sql =
                "SELECT id, ifnull(path,''), ifnull(title,''), ifnull(author,''),"
                "       ifnull(open_count,0), ifnull(total_words,0),"
                "       ifnull(total_time_s,0), ifnull(last_open_us,0),"
                "       ifnull(first_open_us,0)";
            if (hasLastSpine)  sql += ", ifnull(last_spine_id,0)";
            if (hasSpineCount) sql += ", ifnull(spine_count,0)";
            if (hasAnchorRatio) sql += ", ifnull(anchor_ratio,-1.0)";
            sql += " FROM books;";
            srutil::SqliteStmt st;
            note_sql_statement();
            if (st.prepare(db.get(), sql.c_str())) {
                while (st.step() == SQLITE_ROW) {
                    BookRow r;
                    const int64_t id = st.col_int64(0);
                    r.path   = st.col_text(1);
                    r.title  = st.col_text(2);
                    r.author = st.col_text(3);
                    r.openCount  = st.col_int(4);
                    r.totalWords = st.col_int(5);
                    r.cachedTotalSec = st.col_int64(6);
                    r.lastOpenUs  = st.col_int64(7);
                    r.firstOpenUs = st.col_int64(8);
                    int next = 9;
                    if (hasLastSpine)  r.lastSpine  = st.col_int(next++);
                    if (hasSpineCount) r.spineCount = st.col_int(next++);
                    if (hasAnchorRatio) r.anchorRatio = st.col_double(next++);
                    if (r.firstOpenUs > 0 &&
                        (m.firstUseUs == 0 || r.firstOpenUs < m.firstUseUs))
                        m.firstUseUs = r.firstOpenUs;
                    booksById[id] = std::move(r);
                }
            }
            srutil::SqliteStmt cnt;
            note_sql_statement();
            if (cnt.prepare(db.get(), "SELECT COUNT(*) FROM books;") &&
                cnt.step() == SQLITE_ROW) {
                m.bookCount = cnt.col_int(0);
            }
        }
    }

    // ---- Time.db v2（时长事实源；只读） ----
    std::map<std::string, Group> groups;
    {
        srutil::SqliteDb db;
        if (db.open_readonly(dir + "Time.db")) {
            m.timeOk = true;
            const int64_t wstart = window_start_us(days);
            srutil::SqliteStmt st;
            // 过滤用 start_time（有索引）；多回退 6h 兜住「起点在窗口前、结束在窗口内」
            // 的跨窗口行，真正的裁剪在下面按重叠比例做。
            note_sql_statement();
            if (st.prepare(db.get(), wstart > 0
                    ? "SELECT book_id, snap_path, snap_title, snap_authors,"
                      "       spine_id, current_chapter, start_time, end_time, duration "
                      "FROM reading_time WHERE start_time >= ?;"
                    : "SELECT book_id, snap_path, snap_title, snap_authors,"
                      "       spine_id, current_chapter, start_time, end_time, duration "
                      "FROM reading_time;")) {
                if (wstart > 0) st.bind_int64(1, wstart - 6LL * 3600 * US);
                while (st.step() == SQLITE_ROW) {
                    const int64_t bid = st.col_int64(0);
                    const std::string snapPath  = st.col_text(1);
                    const std::string snapTitle = st.col_text(2);
                    const std::string snapAuthor= st.col_text(3);
                    int64_t s = st.col_int64(6);
                    int64_t e = st.col_int64(7);
                    int64_t dur = st.col_int64(8);
                    if (dur <= 0 && e > s) dur = e - s;
                    if (dur <= 0) continue;
                    // 窗口裁剪：只保留落在窗口内的部分，时长按重叠比例折算。
                    if (wstart > 0) {
                        if (e <= wstart) continue;
                        if (s < wstart && e > s) {
                            dur = static_cast<int64_t>(static_cast<double>(dur) *
                                  static_cast<double>(e - wstart) /
                                  static_cast<double>(e - s));
                            s = wstart;
                        }
                        if (dur <= 0) continue;
                    }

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
            }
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

    for (const auto& [dayNum, us] : m.perDayUs) {
        if (dayNum > todayNum - 30) m.last30Sec += static_cast<int64_t>(us / US);
    }

    const auto todayIt = m.perDayUs.find(todayNum);
    m.todaySec = todayIt == m.perDayUs.end() ? 0 : static_cast<int64_t>(todayIt->second / US + 0.5);

    if (hasNow) {
        // 滚动窗口口径（规范 §10.4）：这里的数就是「近 30 天」，不是本地日历月。
        // 日历月会让 1 号和 31 号给出同样好看的数，读者无法据此比较；滚动窗口与
        // 时间轴（last30）同一套语义，界面与 CSV/导出也只有一个口径。
        const double monthUs = rolling_days_us(m.perDayUs, todayNum, 30);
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
                    b.lastSpine = row.lastSpine;
                    b.spineCount = row.spineCount;
                    b.anchorRatio = row.anchorRatio;
                    b.cachedTotalSec = row.cachedTotalSec;
                    b.lastSpine = row.lastSpine;
                    b.spineCount = row.spineCount;
                    b.firstOpenUs = row.firstOpenUs;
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
    // 窗口视图（days > 0）只列窗口内有阅读的书，避免「近 7 天」里塞满没读过的书。
    for (const auto& [id, row] : booksById) {
        if (days > 0 || usedKeys.count(row.path)) continue;
        BookStat b;
        b.key = row.path;
        b.path = row.path;
        b.title = row.title;
        b.author = row.author;
        b.openCount = row.openCount;
        b.totalWords = row.totalWords;
        b.lastSpine = row.lastSpine;
        b.spineCount = row.spineCount;
        b.anchorRatio = row.anchorRatio;
        b.cachedTotalSec = row.cachedTotalSec;
        b.lastSpine = row.lastSpine;
        b.spineCount = row.spineCount;
        b.totalSec = row.cachedTotalSec;
        b.firstOpenUs = row.firstOpenUs;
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

Model load(const std::string& dir8, int days)
{
    std::string dir = dir8;
    while (!dir.empty() && (dir.back() == '/' || dir.back() == '\\')) dir.pop_back();
    dir += '/';
    // WAL 感知签名（见 DbSignature.h）：只提交到 -wal、主库未 checkpoint 时也必须失效。
    // 缓存是进程内单槽，签名必须带上**目录**：两个数据目录的文件大小与秒级 mtime
    // 完全可能相同（空库与新库都是同一模板），只哈希文件会把 A 库的结果发给 B 库。
    const std::string sig = dir + "|" + dbsig::file_signature(dir + "Books.db") + "|" +
                            dbsig::file_signature(dir + "Time.db") + "|days=" +
                            std::to_string(days);

    static std::mutex mtx;
    static bool cached_valid = false;
    static std::string cached_sig;
    static Model cached_model;
    std::lock_guard<std::mutex> lk(mtx);
    if (cached_valid && cached_sig == sig) return cached_model;
    Model m = load_uncached(dir8, days);
    cached_model = m;
    cached_sig = sig;
    cached_valid = true;
    return m;
}

} // namespace stats_model
