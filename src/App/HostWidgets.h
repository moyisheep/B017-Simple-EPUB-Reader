#pragma once
// HostWidgets.height — 宿主侧的数据结构与列表控件（BookChapterSource / FbsSession /
// BookStat / StatsData / FindHit / FindHitList / PaletteList）。

#include <algorithm>
#include "StatsPageData.h"   // StatsPage + stats_page::build（统计页整页数据）

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "../Widgets/Widgets.h"
#include "../Platform/Platform.h"

#include "../Book/Book.h"
#include "../Core/FullBookSearch.h"   // fbs::IChapterSource, fbs::Searcher, fbs::Hit
#include "../Core/SelectionModel.h"   // sel::Point (palette float panel)
#include "PaletteCatalog.h"           // palette::Entry
#include "ScrollBar.h"                // ScrollBar (FindHitList member)
#include "WxPortableHost.h"           // open_book
#include "ChapterTextCache.h"         // chapter_text_cache_get/put
#include "GenerationGate.h"           // uigate::GenerationGate

namespace ui_portable {

// 控件客户坐标 ↔ 屏幕坐标（原 wxWindow::ClientToScreen / ScreenToClient）。
inline widgets::Point client_to_screen(widgets::Widget* w, widgets::Point p)
{
    int ax = 0, ay = 0;
    for (widgets::Widget* q = w; q; q = q->parent()) { ax += q->rect().x; ay += q->rect().y; }
    if (w) {
        if (SDL_Window* win = w->sdl_window()) {
            SDL_Point wp{0, 0};
            SDL_GetWindowPosition(win, &wp.x, &wp.y);
            ax += wp.x;
            ay += wp.y;
        }
    }
    return widgets::Point(ax + p.x, ay + p.y);
}

inline widgets::Point screen_to_client(widgets::Widget* w, widgets::Point p)
{
    const widgets::Point s = client_to_screen(w, widgets::Point(0, 0));
    return widgets::Point(p.x - s.x, p.y - s.y);
}

class JobToken;   // forward (C2: unified task-queue token)

std::string html_to_plain(const std::string& html);

// 文件拖放：SDL_EVENT_DROP_FILE（宿主的 SDL 事件循环把它转到这里）。
struct BookDropTarget {
    bool on_drop_files(const std::vector<std::string>& files) {
        if (files.empty()) return false;
        open_book(files[0]);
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

// B-P1-2：全书搜索后台扫描会话。B2：scanBook 与主 Book 共享（只读并发），
// cancel/换书先 join 再释放；UI 仅读原子快照。
struct FbsSession {
    std::string query;
    std::shared_ptr<Book> scanBook;
    std::unique_ptr<BookChapterSource> source;
    std::unique_ptr<fbs::Searcher> searcher;
    std::shared_ptr<JobToken> jobToken;
    std::atomic<bool> stop{false};
    std::atomic<bool> done{false};
    std::atomic<int> scanned{0};
    std::atomic<int> total{0};
    std::atomic<int> hitCount{0};
    std::atomic<int> hitChapters{0};
    std::atomic<long long> elapsedUs{0};
};

struct BookStat
{
    std::string title;
    std::string author;
    std::string path;
    bool        orphan = false;
    int         openCount = 0;
    int         totalWords = 0;
    int64_t     totalSec = 0;
    int64_t     cachedTotalSec = 0;
    int64_t     firstOpenUs = 0;
    int64_t     lastOpenUs = 0;
    int         sessionCount = 0;
    int64_t     avgSessionSec = 0;
    int64_t     longestSessionUs = 0;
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
    int64_t monthSec = 0;
    int64_t last30Sec = 0;
    int64_t dayAvgSec = 0;
    int     streak   = 0;
    int     bookCount = 0;
    int64_t weekTotalSec = 0;
    int     weekActiveDays = 0;
    double  day7Sec[7] = {};
    int64_t day7Num[7] = {};
    int64_t todayNum  = 0;
    std::string day7Label[7];
    std::array<int64_t, 24> hourUs{};
    std::vector<StatsDayBucket> last30;
    std::vector<StatsDayBucket> heatDays;
    int64_t longestSessionSec = 0;
    std::vector<BookStat> books;
};

struct FindHit
{
    std::string chapter;
    std::string context;
    size_t hit_off = 0;
    size_t hit_len = 0;
    int    spine = -1;
    size_t chapter_offset = 0;
};

class FindHitList : public widgets::Widget
{
public:
    std::function<void(int)> OnSelect;

    explicit FindHitList(widgets::Widget* parent)
        : widgets::Widget(parent, widgets::Rect(0, 0, 0, 0), widgets::kBorderNone)
    {
        m_scroll = new ScrollBar(this, widgets::Rect(0, 0, 16, 0));
        m_scroll->on_scroll = [this](ScrollEvent, int) { OnScroll(); };
    }

    void SetHits(std::vector<FindHit> hits, std::vector<size_t> plainOffsets)
    {
        m_hits = std::move(hits);
        m_plain = std::move(plainOffsets);
        m_queried = true;
        m_sel = -1; m_hover = -1; m_top = 0;
        SyncScroll();
        invalidate();
    }
    void Clear()
    {
        m_hits.clear(); m_plain.clear();
        m_queried = false;
        m_sel = -1; m_hover = -1; m_top = 0;
        SyncScroll();
        invalidate();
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
        invalidate();
    }
    size_t PlainOffset(int i) const
    {
        return i >= 0 && i < static_cast<int>(m_plain.size()) ? m_plain[i] : 0;
    }

    void on_paint(widgets::Canvas& c) override;

    bool on_event(const SDL_Event& e) override
    {
        switch (e.type) {
        case SDL_EVENT_MOUSE_MOTION:
            m_hover = HitTest(widgets::Point(static_cast<int>(e.motion.x) - rect().x,
                                             static_cast<int>(e.motion.y) - rect().y));
            invalidate();
            return false;
        case SDL_EVENT_WINDOW_MOUSE_LEAVE:
            m_hover = -1;
            invalidate();
            return false;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            if (e.button.button == SDL_BUTTON_LEFT) {
                const int r = HitTest(widgets::Point(static_cast<int>(e.button.x) - rect().x,
                                                     static_cast<int>(e.button.y) - rect().y));
                if (r >= 0) { SetSelection(r); if (OnSelect) OnSelect(r); }
                return true;
            }
            return false;
        case SDL_EVENT_MOUSE_WHEEL: {
            const int d = e.wheel.y > 0.0f ? -1 : 1;
            m_top = std::clamp(m_top + d, 0, std::max(0, static_cast<int>(m_hits.size()) - VisRows()));
            SyncScroll();
            invalidate();
            return true;
        }
        default:
            return false;
        }
    }

private:
    std::vector<FindHit> m_hits;
    std::vector<size_t> m_plain;
    ScrollBar* m_scroll = nullptr;
    int m_sel = -1, m_hover = -1, m_top = 0;
    bool m_queried = false;

    double DpiS() const { const double d = plat::ui_scale_factor(); return d > 0.0 ? d : 1.0; }
    int RowH() const { return std::max(30, static_cast<int>(40 * DpiS())); }
    int VisRows() const { return std::max(1, client_size().y / RowH()); }

    void SyncScroll()
    {
        const int maxTop = std::max(0, static_cast<int>(m_hits.size()) - VisRows());
        m_top = std::clamp(m_top, 0, maxTop);
        if (m_scroll)
            m_scroll->SetScrollbar(m_top, VisRows(), static_cast<int>(m_hits.size()), VisRows());
    }
    int HitTest(const widgets::Point& p) const
    {
        const int row = m_top + p.y / RowH();
        return row >= 0 && row < static_cast<int>(m_hits.size()) ? row : -1;
    }
    void OnScroll()
    {
        if (m_scroll) m_top = m_scroll->GetThumbPosition();
        SyncScroll();
        invalidate();
    }
};

class PaletteList : public widgets::Widget
{
public:
    std::function<void(int)> OnActivate;

    explicit PaletteList(widgets::Widget* parent)
        : widgets::Widget(parent, widgets::Rect(0, 0, 0, 0), widgets::kBorderNone)
    {
    }

    void SetRows(std::vector<palette::Entry> rows)
    {
        m_rows = std::move(rows);
        m_sel = m_rows.empty() ? -1 : 0;
        m_hover = -1; m_top = 0;
        invalidate();
    }
    int GetSelection() const { return m_sel; }
    void SetSelection(int idx)
    {
        if (idx < 0 || idx >= static_cast<int>(m_rows.size())) return;
        m_sel = idx;
        if (idx < m_top) m_top = idx;
        else if (idx >= m_top + VisRows()) m_top = idx - VisRows() + 1;
        invalidate();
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

    void on_paint(widgets::Canvas& c) override;

    bool on_event(const SDL_Event& e) override
    {
        switch (e.type) {
        case SDL_EVENT_MOUSE_MOTION:
            m_hover = HitTest(widgets::Point(static_cast<int>(e.motion.x) - rect().x,
                                             static_cast<int>(e.motion.y) - rect().y));
            invalidate();
            return false;
        case SDL_EVENT_WINDOW_MOUSE_LEAVE:
            m_hover = -1;
            invalidate();
            return false;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            if (e.button.button == SDL_BUTTON_LEFT) {
                const int r = HitTest(widgets::Point(static_cast<int>(e.button.x) - rect().x,
                                                     static_cast<int>(e.button.y) - rect().y));
                if (r >= 0) { SetSelection(r); if (OnActivate) OnActivate(r); }
                return true;
            }
            return false;
        case SDL_EVENT_MOUSE_WHEEL: {
            const int d = e.wheel.y > 0.0f ? -1 : 1;
            m_top = std::clamp(m_top + d, 0, std::max(0, static_cast<int>(m_rows.size()) - VisRows()));
            invalidate();
            return true;
        }
        default:
            return false;
        }
    }

private:
    std::vector<palette::Entry> m_rows;
    int m_sel = -1, m_hover = -1, m_top = 0;

    double DpiS() const { const double d = plat::ui_scale_factor(); return d > 0.0 ? d : 1.0; }
    int RowH() const { return std::max(28, static_cast<int>(32 * DpiS())); }
    int VisRows() const { return std::max(1, client_size().y / RowH()); }

    int HitTest(const widgets::Point& p) const
    {
        const int row = m_top + p.y / RowH();
        return row >= 0 && row < static_cast<int>(m_rows.size()) ? row : -1;
    }
};

} // namespace ui_portable
