#pragma once
// Split from HostInternal.h — BookDropTarget, BookChapterSource, FbsSession,
// BookStat, StatsDayBucket, StatsData, FindHit, FindHitList, PaletteList.

#include <algorithm>
#include "StatsPageData.h"   // StatsPage + stats_page::build（统计页整页数据）

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <wx/panel.h>
#include <wx/dnd.h>
#include <wx/event.h>
#include <wx/scrolbar.h>
#include <wx/font.h>

#include "../Book/Book.h"
#include "../Core/FullBookSearch.h"   // fbs::IChapterSource, fbs::Searcher, fbs::Hit
#include "../Core/SelectionModel.h"   // sel::Point (palette float panel)
#include "PaletteCatalog.h"           // palette::Entry
#include "UiScrollBar.h"             // UiScrollBar (FindHitList member)
#include "WxPortableHost.h"            // open_book (used by BookDropTarget::OnDropFiles)
#include "ChapterTextCache.h"        // chapter_text_cache_get/put
#include "GenerationGate.h"          // uigate::GenerationGate (FbsSession uses JobToken fwd)

namespace ui_portable {

class JobToken;   // forward (C2: unified task-queue token)

// Free function from HostInternal.h needed by BookChapterSource::chapter_plain inline body.
std::string html_to_plain(const std::string& html);

class BookDropTarget final : public wxFileDropTarget {
public:
    bool OnDropFiles(wxCoord, wxCoord, const wxArrayString& files) override {
        if (files.empty()) return false;
        open_book(std::string(files[0].utf8_str()));
        return true;
    }
};

class BookChapterSource : public fbs::IChapterSource {
public:
    explicit BookChapterSource(std::shared_ptr<Book> b) : book_(std::move(b)) {}

    int chapter_count() const override {
        if (!book_) return 0;
        return static_cast<int>(book_->get_spine().size());
    }
    std::string chapter_title(int i) const override {
        if (!book_) return {};
        return book_->get_chapter_name_by_id(i);
    }
    // B4：章节纯文本走进程级共享缓存（解压 + 抽文本每章只做一次）。
    // SIMP-30 §3：抽取改走 Book 层统一通道 get_plain_text——TXT 等格式在这里
    // 走自己的廉价路径，不再被"渲染用 HTML"这一步绑住。
    std::string chapter_plain(int i) const override {
        if (!book_) return {};
        const auto& spine = book_->get_spine();
        if (i < 0 || i >= static_cast<int>(spine.size())) return {};
        if (auto hit = chapter_text_cache_get(book_.get(), i)) {
            ++cacheHits_;
            return *hit;
        }
        std::string plain = book_->get_plain_text(i);
        chapter_text_cache_put(book_, i,
                               std::make_shared<const std::string>(plain));
        ++cacheMisses_;
        return plain;
    }
    int cache_hits() const { return cacheHits_; }
    int cache_misses() const { return cacheMisses_; }
private:
    std::shared_ptr<Book> book_;
    mutable int cacheHits_ = 0;
    mutable int cacheMisses_ = 0;
};

// B-P1-2：全书搜索后台扫描会话（定义于此以便 HostState 持有 shared_ptr 时类型完整；
// worker 线程体在 find_fullbook.cpp）。B2：scanBook 与主 Book 共享（只读并发），
// cancel/换书先 join 再释放；UI 仅读原子快照。
struct FbsSession {
    std::string query;
    std::shared_ptr<Book> scanBook;                  // 主 Book（共享所有权，防换书悬空）
    std::unique_ptr<BookChapterSource> source;
    std::unique_ptr<fbs::Searcher> searcher;
    std::shared_ptr<JobToken> jobToken;              // C2：统一队列任务（wait 等价原 join）
    std::atomic<bool> stop{false};
    std::atomic<bool> done{false};
    std::atomic<int> scanned{0};
    std::atomic<int> total{0};
    std::atomic<int> hitCount{0};
    std::atomic<int> hitChapters{0};
    std::atomic<long long> elapsedUs{0};   // B4：扫描墙钟（worker 结束回填，trace 用）
};

struct BookStat
{
    std::string title;        // books.title（为空回退路径文件名）
    std::string author;       // books.author（可空）
    std::string path;         // books.path（UTF-8 绝对路径，可空）
    bool        orphan = false;      // 碎片在册书已不在 Books.db（孤儿/失联）
    int         openCount = 0;
    int         totalWords = 0;
    int64_t     totalSec = 0;        // Time.db 碎片合计秒（排行/占比口径）
    int64_t     cachedTotalSec = 0;  // Books.db total_time_s 缓存（对照，不参与排行）
    int64_t     firstOpenUs = 0;     // books.first_open_us（微秒；0 = 未知）
    int64_t     lastOpenUs = 0;      // books.last_open_us（微秒）
    int         sessionCount = 0;    // 会话段数（30 分钟间隔切分，近似）
    int64_t     avgSessionSec = 0;   // 累计时长 / 会话数
    int64_t     longestSessionUs = 0;
    // 章节进度来源（Books.db last_spine_id / spine_count）：主页续读卡的百分比
    // 取 (lastSpine+1)/spineCount；spineCount<=0 视为无数据（不画占位 0%）。
    // -1 = 旧库没有这两列（迁移未跑）→ 同样按无数据处理，绝不当 0。
    int         lastSpine = -1;
    int         spineCount = -1;
};

struct StatsDayBucket
{
    int64_t dayNum = 0;
    int64_t us = 0;
};

struct StatsData
{
    bool    timeOk  = false;
    bool    booksOk = false;
    int64_t totalSec = 0;
    int64_t todaySec = 0;
    int64_t monthSec = 0;     // 本月（本地日历月）；旧口径，滚动口径见 last30Sec
    int64_t last30Sec = 0;    // 近 30 个本地日（滚动）合计秒数 —— 界面与导出的「近 30 天」用这个
    int64_t dayAvgSec = 0;    // 近 7 日合计 / 近 7 日活跃天数
    int     streak   = 0;
    int     bookCount = 0;    // Books.db 累计书目数（全表计数，不受 TopN 截断）
    int64_t weekTotalSec = 0;
    int     weekActiveDays = 0;
    double  day7Sec[7] = {};   // index 0 = 6 天前，6 = 今天
    int64_t day7Num[7] = {};
    int64_t todayNum  = 0;
    std::string day7Label[7];
    std::array<int64_t, 24> hourUs{};          // 24h 时段分布（碎片开始时刻本地小时）
    std::vector<StatsDayBucket> last30;        // 近 30 天趋势（旧 → 新）
    std::vector<StatsDayBucket> heatDays;       // 热力图：所有有阅读记录的日（旧 → 新）
    int64_t longestSessionSec = 0;             // 全局最长单次阅读（秒）
    std::vector<BookStat> books;
};

struct FindHit
{
    std::string chapter;   // 章名行
    std::string context;   // 上下文纯文本（UTF-8）
    size_t hit_off = 0;    // 命中段在 context 内字节偏移
    size_t hit_len = 0;    // 命中段字节长度
    int    spine = -1;     // A1-1：章节下标（全书模式；章节内查找为 -1）
    size_t chapter_offset = 0; // A1-1：命中段在本章纯文本内偏移（章内定位）
};

class FindHitList : public wxPanel
{
public:
    std::function<void(int)> OnSelect;

    explicit FindHitList(wxWindow* parent)
        : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE)
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        m_scroll = new UiScrollBar(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxSB_VERTICAL);
        Bind(wxEVT_PAINT, &FindHitList::OnPaint, this);
        Bind(wxEVT_MOTION, &FindHitList::OnMotion, this);
        Bind(wxEVT_LEAVE_WINDOW, &FindHitList::OnLeave, this);
        Bind(wxEVT_LEFT_DOWN, &FindHitList::OnDown, this);
        Bind(wxEVT_MOUSEWHEEL, &FindHitList::OnWheel, this);
        Bind(wxEVT_SCROLL_TOP, &FindHitList::OnScroll, this);
        Bind(wxEVT_SCROLL_BOTTOM, &FindHitList::OnScroll, this);
        Bind(wxEVT_SCROLL_LINEUP, &FindHitList::OnScroll, this);
        Bind(wxEVT_SCROLL_LINEDOWN, &FindHitList::OnScroll, this);
        Bind(wxEVT_SCROLL_PAGEUP, &FindHitList::OnScroll, this);
        Bind(wxEVT_SCROLL_PAGEDOWN, &FindHitList::OnScroll, this);
        Bind(wxEVT_SCROLL_THUMBTRACK, &FindHitList::OnScroll, this);
        Bind(wxEVT_SIZE, [](wxSizeEvent& e) { e.Skip(); });
    }

    void SetHits(std::vector<FindHit> hits, std::vector<size_t> plainOffsets)
    {
        m_hits = std::move(hits);
        m_plain = std::move(plainOffsets);
        m_queried = true;
        m_sel = -1; m_hover = -1; m_top = 0;
        SyncScroll();
        Refresh(false);
    }
    void Clear()
    {
        m_hits.clear(); m_plain.clear();
        m_queried = false;
        m_sel = -1; m_hover = -1; m_top = 0;
        SyncScroll();
        Refresh(false);

    }
    int GetSelection() const { return m_sel; }
    int Count() const { return static_cast<int>(m_hits.size()); }
    bool Queried() const { return m_queried; }
    void SetSelection(int idx)
    {
        if (idx < 0 || idx >= static_cast<int>(m_hits.size())) return;
        m_sel = idx;
        if (idx < m_top) m_top = idx;
        else if (idx >= m_top + VisRows()) m_top = idx - VisRows() + 1;
        SyncScroll();
        Refresh(false);
    }
    size_t PlainOffset(int i) const
    {
        return i >= 0 && i < static_cast<int>(m_plain.size()) ? m_plain[i] : 0;
    }

private:
    std::vector<FindHit> m_hits;
    std::vector<size_t> m_plain;
    UiScrollBar* m_scroll = nullptr;
    int m_sel = -1, m_hover = -1, m_top = 0;
    bool m_queried = false;   // 是否已发起过查找（区分"待输入"与"无匹配"空态）

    double DpiS() const { const wxSize d = GetDPI(); return d.y > 0 ? d.y / 96.0 : 1.0; }
    int RowH() const { return std::max(30, static_cast<int>(40 * DpiS())); }
    int VisRows() const { return std::max(1, GetClientSize().GetHeight() / RowH()); }

    void SyncScroll()
    {
        const int maxTop = std::max(0, static_cast<int>(m_hits.size()) - VisRows());
        m_top = std::clamp(m_top, 0, maxTop);
        if (m_scroll)
            m_scroll->SetScrollbar(m_top, VisRows(), static_cast<int>(m_hits.size()), VisRows());
    }
    int HitTest(const wxPoint& p) const
    {
        const int row = m_top + p.y / RowH();
        return row >= 0 && row < static_cast<int>(m_hits.size()) ? row : -1;
    }
    void OnPaint(wxPaintEvent&);
    void OnMotion(wxMouseEvent& e) { m_hover = HitTest(e.GetPosition()); Refresh(false); e.Skip(); }
    void OnLeave(wxMouseEvent&) { m_hover = -1; Refresh(false); }
    void OnDown(wxMouseEvent& e)
    {
        const int r = HitTest(e.GetPosition());
        if (r >= 0) { SetSelection(r); if (OnSelect) OnSelect(r); }
    }
    void OnWheel(wxMouseEvent& e)
    {
        const int d = e.GetWheelRotation() > 0 ? -1 : 1;
        m_top = std::clamp(m_top + d, 0, std::max(0, static_cast<int>(m_hits.size()) - VisRows()));
        SyncScroll(); Refresh(false);
    }
    void OnScroll(wxScrollEvent&)
    {
        if (m_scroll) m_top = m_scroll->GetThumbPosition();
        SyncScroll(); Refresh(false);
    }
};

class PaletteList : public wxPanel
{
public:
    std::function<void(int)> OnActivate;

    explicit PaletteList(wxWindow* parent)
        : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE)
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        Bind(wxEVT_PAINT, &PaletteList::OnPaint, this);
        Bind(wxEVT_MOTION, &PaletteList::OnMotion, this);
        Bind(wxEVT_LEAVE_WINDOW, &PaletteList::OnLeave, this);
        Bind(wxEVT_LEFT_DOWN, &PaletteList::OnDown, this);
        Bind(wxEVT_MOUSEWHEEL, &PaletteList::OnWheel, this);
    }

    void SetRows(std::vector<palette::Entry> rows)
    {
        m_rows = std::move(rows);
        m_sel = m_rows.empty() ? -1 : 0;
        m_hover = -1; m_top = 0;
        Refresh(false);
    }
    int GetSelection() const { return m_sel; }
    void SetSelection(int idx)
    {
        if (idx < 0 || idx >= static_cast<int>(m_rows.size())) return;
        m_sel = idx;
        if (idx < m_top) m_top = idx;
        else if (idx >= m_top + VisRows()) m_top = idx - VisRows() + 1;
        Refresh(false);
    }
    void MoveSelection(int delta)
    {
        if (m_rows.empty()) return;
        const int next = std::clamp(m_sel + delta, 0, static_cast<int>(m_rows.size()) - 1);
        SetSelection(next);
    }
    const palette::Entry* Row(int i) const
    {
        return i >= 0 && i < static_cast<int>(m_rows.size()) ? &m_rows[i] : nullptr;
    }

private:
    std::vector<palette::Entry> m_rows;
    int m_sel = -1, m_hover = -1, m_top = 0;

    double DpiS() const { const wxSize d = GetDPI(); return d.y > 0 ? d.y / 96.0 : 1.0; }
    int RowH() const { return std::max(28, static_cast<int>(32 * DpiS())); }
    int VisRows() const { return std::max(1, GetClientSize().GetHeight() / RowH()); }

    int HitTest(const wxPoint& p) const
    {
        const int row = m_top + p.y / RowH();
        return row >= 0 && row < static_cast<int>(m_rows.size()) ? row : -1;
    }
    void OnPaint(wxPaintEvent&);
    void OnMotion(wxMouseEvent& e) { m_hover = HitTest(e.GetPosition()); Refresh(false); e.Skip(); }
    void OnLeave(wxMouseEvent&) { m_hover = -1; Refresh(false); }
    void OnDown(wxMouseEvent& e)
    {
        const int r = HitTest(e.GetPosition());
        if (r >= 0) { SetSelection(r); if (OnActivate) OnActivate(r); }
    }
    void OnWheel(wxMouseEvent& e)
    {
        const int d = e.GetWheelRotation() > 0 ? -1 : 1;
        m_top = std::clamp(m_top + d, 0, std::max(0, static_cast<int>(m_rows.size()) - VisRows()));
        Refresh(false);
    }
};

} // namespace ui_portable
