#include "StatsPageData.h"

#include "../Book/ReadingRecorder.h"   // S1：坏库归档记录（进程级）

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <map>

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

    readstats::Params params;
    params.now_us = now_us;
    params.tz_offset_min = local_tz_offset_min(now_us);

    const stats_model::RowPage page = stats_model::load_rows(dir8, out.days, cancel);
    out.timeOk = page.timeOk;
    if (page.cancelled) {
        out.cancelled = true;
        return;   // 放弃这一次：调用方会丢弃结果（不读完再丢）
    }

    // S1：坏库归档的说明要常驻，但只在真的发生过的那次启动里出现。
    {
        const DbRecoveryInfo rec = last_db_recovery();
        out.dbRecovered = rec.hit;
        out.dbArchiveName = rec.archiveName;
        out.dbRecoveryMode = rec.hit
            ? (rec.mode == DbRecoveryMode::Unavailable ? 2 : 1) : 0;
    }

    out.meta = stats_model::load(dir8, out.days);
    out.empty = page.rows.empty();
    out.totalRows = page.totalRows;

    const readstats::Range range = readstats::range_days(out.days, now_us, params.tz_offset_min);

    std::map<std::string, bool> paged;
    for (const auto& b : out.meta.books) paged[b.path] = is_paged_book(b.path);
    for (const auto& r : page.rows) {
        if (paged.find(r.book_key) == paged.end()) paged[r.book_key] = is_paged_book(r.book_key);
    }

    out.summary = readstats::summarize(page.rows, params);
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

    out.buildUs = std::chrono::duration_cast<std::chrono::microseconds>(clock::now() - began).count();
}

} // namespace stats_page
