#include "StatsPageData.h"

#include "../Book/ReadingRecorder.h"   // S1：坏库归档记录（进程级）

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <map>
#include <mutex>

namespace stats_page {
namespace {

int local_tz_offset_min(int64_t now_us)
{
    const time_t sec = static_cast<time_t>(now_us / 1000000);
    std::tm lt{};
#if defined(_WIN32)
    if (localtime_s(&lt, &sec) != 0) return 480;
    const time_t as_utc = _mkgmtime(&lt);
#else
    if (localtime_r(&sec, &lt) == nullptr) return 480;
    const time_t as_utc = timegm(&lt);
#endif
    return static_cast<int>((as_utc - sec) / 60);
}

// 数据签名：两个库（含 -wal）的 size+mtime。WAL 模式下新行只追加进 -wal，
// 主库 size/mtime 不动 —— 只看主库会把「刚读过书」判成没变（code-conventions 同款坑）。
struct DataEpoch {
    int64_t timeSize = 0, timeMtime = 0, timeWalSize = 0, timeWalMtime = 0;
    int64_t booksSize = 0, booksMtime = 0, booksWalSize = 0, booksWalMtime = 0;

    bool operator==(const DataEpoch& o) const
    {
        return timeSize == o.timeSize && timeMtime == o.timeMtime &&
               timeWalSize == o.timeWalSize && timeWalMtime == o.timeWalMtime &&
               booksSize == o.booksSize && booksMtime == o.booksMtime &&
               booksWalSize == o.booksWalSize && booksWalMtime == o.booksWalMtime;
    }
    bool operator!=(const DataEpoch& o) const { return !(*this == o); }
};

void file_sig(const std::string& path, int64_t& size, int64_t& mtime)
{
    std::error_code ec;
    const std::uintmax_t sz = std::filesystem::file_size(path, ec);
    if (ec) { size = -1; mtime = -1; return; }
    size = static_cast<int64_t>(sz);
    const auto t = std::filesystem::last_write_time(path, ec);
    mtime = ec ? -1 : static_cast<int64_t>(t.time_since_epoch().count());
}

DataEpoch data_epoch(const std::string& dir8)
{
    std::string dir = dir8;
    while (!dir.empty() && (dir.back() == '/' || dir.back() == static_cast<char>(92)))
        dir.pop_back();
    dir += '/';
    DataEpoch e;
    file_sig(dir + "Time.db", e.timeSize, e.timeMtime);
    file_sig(dir + "Time.db-wal", e.timeWalSize, e.timeWalMtime);
    file_sig(dir + "Books.db", e.booksSize, e.booksMtime);
    file_sig(dir + "Books.db-wal", e.booksWalSize, e.booksWalMtime);
    return e;
}

struct PageCacheEntry {
    DataEpoch epoch;
    StatsPage page;
};

std::mutex g_cacheMutex;
std::map<std::string, PageCacheEntry> g_pageCache;
constexpr std::size_t kPageCacheMax = 6;

// SR_STATS_NOCACHE=1 关掉页级缓存（反臂/诊断用；每次读 env，测试可在同一进程里开关）。
bool cache_enabled()
{
    const char* v = std::getenv("SR_STATS_NOCACHE");
    return !(v && v[0] != '\0' && v[0] != '0');
}

std::string lower_ext(const std::string& path)
{
    const size_t dot = path.find_last_of('.');
    if (dot == std::string::npos) return {};
    std::string ext = path.substr(dot);
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext;
}

} // namespace

bool is_paged_book(const std::string& book_key)
{
    const std::string ext = lower_ext(book_key);
    return ext == ".pdf" || ext == ".cbz" || ext == ".cbr" || ext == ".cb7" ||
           ext == ".djvu" || ext == ".djv";
}

int64_t trend_bucket_us(int days)
{
    // 短范围按日；「全部」与长范围按周，避免上千根柱子糊成一条。
    const int64_t day = 86400LL * 1000000;
    return (days <= 0 || days > 90) ? 7 * day : day;
}

std::string db_recovery_hint_key(int mode)
{
    if (mode == 2) return "stats.db.unavailable";
    if (mode == 1) return "stats.db.recovered";
    return std::string();
}

void build(const std::string& dir8, int days, const std::atomic<bool>* cancel,
           StatsPage& out, const WordsFn& words_fn)
{
    using clock = std::chrono::steady_clock;
    const auto began = clock::now();

    out = StatsPage();
    out.days = days < 0 ? 0 : days;

    const int64_t now_us = std::chrono::duration_cast<std::chrono::microseconds>(
                               std::chrono::system_clock::now().time_since_epoch())
                               .count();

    // 页级缓存（SIMP-79）：切 scope A→B→A 时第二次 A 不重扫行、不重读书。
    const int tz_now = local_tz_offset_min(now_us);
    const int64_t today_num = readstats::day_number(now_us, tz_now);
    const std::string cacheKey = std::string(dir8) + "|" + std::to_string(out.days) + "|" +
                                 std::to_string(today_num) + "|" + (words_fn ? "w" : "-");
    // 坏库归档说明是「本进程本次启动」的状态，不属于可缓存的聚合结果：
    // 每次装配都从进程态取（缓存里存的是 false，命中后在这里补上）。
    const DbRecoveryInfo recovery = last_db_recovery();
    const auto apply_recovery = [&out, &recovery]() {
        out.dbRecovered = recovery.hit;
        out.dbArchiveName = recovery.archiveName;
        out.dbRecoveryMode = recovery.hit
            ? (recovery.mode == DbRecoveryMode::Unavailable ? 2 : 1) : 0;
    };

    const bool useCache = cache_enabled() && !(cancel && cancel->load());
    DataEpoch epoch;
    if (useCache) {
        epoch = data_epoch(dir8);
        std::lock_guard<std::mutex> lock(g_cacheMutex);
        const auto it = g_pageCache.find(cacheKey);
        if (it != g_pageCache.end() && it->second.epoch == epoch) {
            out = it->second.page;
            apply_recovery();
            out.fromCache = true;
            out.buildUs = std::chrono::duration_cast<std::chrono::microseconds>(
                              clock::now() - began).count();
            return;
        }
    }

    readstats::Params params;
    params.now_us = now_us;
    params.tz_offset_min = tz_now;

    const stats_model::RowPage page = stats_model::load_rows(dir8, out.days, cancel);
    out.timeOk = page.timeOk;
    if (page.cancelled) {
        out.cancelled = true;
        return;   // 放弃这一次：调用方会丢弃结果（不读完再丢）
    }

    // S1：坏库归档的说明要常驻，但只在真的发生过的那次启动里出现。
    apply_recovery();

    out.meta = stats_model::load(dir8, out.days);
    out.empty = page.rows.empty();
    out.totalRows = page.totalRows;

    const readstats::Range range = readstats::range_days(out.days, now_us, params.tz_offset_min);

    std::map<std::string, bool> paged;
    for (const auto& b : out.meta.books) paged[b.path] = is_paged_book(b.path);
    for (const auto& r : page.rows) {
        if (paged.find(r.book_key) == paged.end()) paged[r.book_key] = is_paged_book(r.book_key);
    }

    // 同一把 range 尺：KPI 与柱图/趋势必须相等（旧实现 summarize 不裁 range）。
    out.summary = readstats::summarize(page.rows, params, range);
    out.heat = readstats::heatmap(page.rows, params, range);
    out.hours = readstats::hour_distribution(page.rows, params, range);
    out.trend = readstats::trend(page.rows, params, range, trend_bucket_us(out.days), paged);
    out.perBook = readstats::per_book(page.rows, params, range);

    // 完成情况是「书的当前状态」，不是「这段时间的聚合」：一律按全库书算。
    // 按窗口算的话「弃读」永远出不来——能从窗口里选中的书，最后一次打开必然在窗口内。
    const int64_t abandon_days = 30;
    const stats_model::Model allBooks = (out.days == 0) ? out.meta : stats_model::load(dir8, 0);
    for (const auto& b : allBooks.books) {
        if (b.openCount <= 0 && b.totalSec <= 0) continue;
        readstats::BookProgress progress;
        progress.book_key = b.path;
        progress.last_spine = b.lastSpine;
        progress.spine_count = b.spineCount;
        progress.anchor_ratio = b.anchorRatio;
        progress.last_open_us = b.lastOpenUs;
        switch (readstats::completion_of(progress, now_us, abandon_days).state) {
        case readstats::CompletionState::Finished:   ++out.finished; break;
        case readstats::CompletionState::InProgress: ++out.inProgress; break;
        case readstats::CompletionState::Abandoned:  ++out.abandoned; break;
        case readstats::CompletionState::Unknown:    ++out.completionUnknown; break;
        }
    }

    // 读速：逐书字数（章节字数由作字节按比例摊）交给 readstats，按「同章相邻两行的
    // progress 差」算字/分。样本不足 → Unknown（界面「样本不足」）；无字数/页族书 →
    // NotApplicable（界面「—」）。两者都不写 0。
    if (words_fn) {
        std::map<std::string, readstats::BookWords> words;
        words_fn(out.meta.books, words);
        out.speedCpm = readstats::reading_speed_cpm(page.rows, words, params);
    } else {
        out.speedCpm = readstats::Maybe<double>::not_applicable();
    }

    if (useCache && !out.cancelled) {
        std::lock_guard<std::mutex> lock(g_cacheMutex);
        if (g_pageCache.size() >= kPageCacheMax) g_pageCache.clear();
        PageCacheEntry entry;
        entry.epoch = epoch;
        entry.page = out;
        entry.page.dbRecovered = false;
        entry.page.dbArchiveName.clear();
        entry.page.dbRecoveryMode = 0;
        entry.page.fromCache = false;
        g_pageCache[cacheKey] = std::move(entry);
    }

    out.buildUs = std::chrono::duration_cast<std::chrono::microseconds>(clock::now() - began).count();
}

void clear_cache()
{
    std::lock_guard<std::mutex> lock(g_cacheMutex);
    g_pageCache.clear();
}

} // namespace stats_page
