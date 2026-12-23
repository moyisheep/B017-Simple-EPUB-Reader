// 统计页整页数据装配（SIMP-18）。只依赖 Book 层，不碰 wx——
// 这样 UI 只需读结果，装配全程可测、可在工作线程跑。
#pragma once

#include "../Book/ReadingStats.h"
#include "../Book/StatsModel.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

// 统计页整页数据（范围化）。由 build 在工作线程装配，UI 只读它画图；
// 「全部」档的读库时间就是这里的 buildUs。
struct StatsPage
{
    int     days = 7;              // 0 = 全部
    bool    timeOk = false;
    bool    cancelled = false;
    bool    empty = true;          // 这个范围内一条记录都没有
    // 全库记录数（不受范围影响）：empty && totalRows > 0 = 「这段时间没读」，
    // empty && totalRows == 0 = 「还没读过」——两者空态文案与主操作不同。
    int64_t totalRows = 0;
    int64_t buildUs = 0;           // 装配耗时（读库 + 聚合）
    bool    fromCache = false;     // 本次装配命中页级缓存（没有重扫行/书）
    // S1：本次启动发生过坏库归档时，统计页常驻一行说明（只显示一次，不是每次启动都弹）。
    bool        dbRecovered = false;
    std::string dbArchiveName;
    // 0 = 没发生；1 = 已归档重建；2 = 坏库但改名失败（本次不记录，原库未动）。
    int         dbRecoveryMode = 0;

    readstats::Summary summary;
    readstats::Heatmap heat;
    readstats::HourDistribution hours;
    readstats::Trend trend;
    readstats::PerBook perBook;
    stats_model::Model meta;        // 书元数据/进度（完成率、书名用）
    readstats::Maybe<double> speedCpm;

    int finished = 0;
    int inProgress = 0;
    int abandoned = 0;
    int completionUnknown = 0;
};

namespace stats_page {

// 读速的逐书字数来源（App 侧实现读 book_cache；测试侧可注入手工数据）。
using WordsFn = std::function<void(const std::vector<stats_model::BookStat>&,
                                   std::map<std::string, readstats::BookWords>&)>;

// days < 0 视为 0（全部）。cancel 非空时读库中途可中止，中止后 out.cancelled = true。
// words 为空 → 不接读速（speedCpm = 不适用）。
//
// 页级缓存：键 = (data_dir, days, 今天本地日, 有没有 words 回调)，失效键 = 两个库
// （含 -wal）的 size+mtime 签名。命中时零条 SQL、零行扫描；`SR_STATS_NOCACHE=1`
// 关掉缓存（反臂用）。签名必须带 -wal：WAL 模式下新行只写 -wal，主库 size/mtime 不变。
void build(const std::string& dir8, int days, const std::atomic<bool>* cancel,
           StatsPage& out, const WordsFn& words = {});

// 清空页级缓存（测试隔离 / 诊断）。
void clear_cache();

// 页族书（spine 即页号）判定：PDF/CBZ/CBR/CB7/DJVU 等按页翻的书。
bool is_paged_book(const std::string& book_key);

// 读速数据源的 App 侧实现（读 book_cache）；供 build 的 words 回调直接传入。
void load_book_words(const std::vector<stats_model::BookStat>& books,
                     std::map<std::string, readstats::BookWords>& out);

// 趋势桶宽：短范围按日，长范围按周，避免「全部」档出现上千根柱子。
int64_t trend_bucket_us(int days);

// S1 提示取值：mode 0 返回空串（不显示那一行），1/2 各返回对应的 lang 键。
// 取值与「显示与否」是同一处判断——避免 UI 与数据层各写一遍而接不上。
std::string db_recovery_hint_key(int mode);

} // namespace stats_page
