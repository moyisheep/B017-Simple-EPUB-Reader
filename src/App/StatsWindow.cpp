// StatsWindow.cpp —— 阅读统计：全自绘界面（wxDC + UiKit，零 HTML / litehtml）。
//
// 左侧固定导航（概览 / 书目 / 章节 / 阅读节律）+ 右侧标题与内容区。
// 书目与章节列表按固定行高虚拟化绘制（仅画可见行），滚轮/键盘/自绘滚动条拖拽，
// 表头点击排序；点击书目下钻到该书目的章节时长页。
#include "StatsWindow.h"

#include "HostInternal.h"
#include "StatsLoadGate.h"
#include "UiKit.h"
#include "ThemeManager.h"
#include "WxPortableHost.h"
#include "../Book/ChapterStats.h"
#include "../Core/Lang.h"
#include "../Core/Theme.h"
#include "../Platform/Platform.h"   // plat::ui_scale_factor：离屏导出按设备像素分配位图

#include <wx/app.h>
#include <wx/frame.h>
#include <wx/sizer.h>
#include <wx/dcmemory.h>
#include <wx/dcbuffer.h>
#include <wx/image.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <numeric>
#include <string>
#include <thread>
#include <vector>

namespace stats_win {

namespace {

using uikit::U8;
using uikit::Col;

enum PageId { kOverview = 0, kBooks = 1, kRhythm = 2, kChapters = 3 };
enum BookColId { ColRank = 0, ColTitle = 1, ColPct = 2, ColDur = 3, ColOpens = 4, ColAvg = 5, ColLast = 6 };
enum BtnId { BtnNone = 0, BtnCsv = 1, BtnMd = 2, BtnBack = 3 };

constexpr int kNavCount = 4;
constexpr int kNavOrder[kNavCount] = { kOverview, kBooks, kChapters, kRhythm };
const char* const kNavKeys[kNavCount] = {
    "stats.nav.overview", "stats.nav.books", "stats.nav.chapters", "stats.nav.rhythm" };
const char* const kNavDefs[kNavCount] = { "概览", "书目", "章节", "阅读节律" };

std::string Tr(const char* key, const char* fallback)
{
    return std::string(lang::tr_or(key, fallback));
}

wxColour OnAccent(const theme::ThemeTokens& t)
{
    const double lum = (0.2126 * t.accent.r + 0.7152 * t.accent.g + 0.0722 * t.accent.b) / 255.0;
    return lum > 0.62 ? Col(t.text_primary) : wxColour(255, 255, 255);
}

struct ColGeom {
    bool shown = false;
    int x = 0;
    int w = 0;
};

struct BookCols {
    int rankX = 0;
    int titleX = 0;
    int titleW = 0;
    ColGeom c[7];
};

struct ChCols {
    ColGeom c[4];   // 0=title 1=dur 2=pct 3=frag
};

class StatsPanel : public wxPanel {
public:
    StatsPanel(wxWindow* parent, int page)
        : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxWANTS_CHARS), page_(NormalizePage(page))
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        Bind(wxEVT_PAINT, &StatsPanel::OnPaint, this);
        Bind(wxEVT_SIZE, &StatsPanel::OnSize, this);
        Bind(wxEVT_MOTION, &StatsPanel::OnMotion, this);
        Bind(wxEVT_LEAVE_WINDOW, &StatsPanel::OnLeave, this);
        Bind(wxEVT_LEFT_DOWN, &StatsPanel::OnLeftDown, this);
        Bind(wxEVT_LEFT_UP, &StatsPanel::OnLeftUp, this);
        Bind(wxEVT_MOUSEWHEEL, &StatsPanel::OnWheel, this);
        Bind(wxEVT_KEY_DOWN, &StatsPanel::OnKey, this);
        Bind(wxEVT_MOUSE_CAPTURE_LOST, &StatsPanel::OnCaptureLost, this);
        Bind(wxEVT_ERASE_BACKGROUND, [](wxEraseEvent&) {});
        ReloadData();
    }

    static int NormalizePage(int p) { return std::clamp(p, 0, 3); }

    ~StatsPanel() override { alive_->store(false); }

    // 测试/出图路径需要「构造完立刻有数据」：关掉异步，改同步装载。
    void EnableSyncLoad()
    {
        forceSync_ = true;
        loadGate_.invalidate();
        chapterGate_.invalidate();
        LoadNow();
    }

    // SIMP-18 S1：统计聚合不再落在 UI 线程（200k 行实测 3.1 s）。这里只起线程，
    // 算完回投；代次号保证重复打开/切书时旧结果被丢弃。出图路径走同步分支。
    void ReloadData()
    {
        if (forceSync_) { LoadNow(); return; }
        const int gen = loadGate_.next();
        loading_ = true;
        Refresh(false);
        auto alive = alive_;
        std::thread([this, gen, alive]() {
            ui_portable::StatsData fresh;
            ui_portable::stats_load(fresh);
            if (!alive->load() || !wxTheApp) return;
            wxTheApp->CallAfter([this, gen, alive, loaded = std::move(fresh)]() mutable {
                if (!alive->load() || !loadGate_.accept(gen)) return;
                ApplyLoaded(std::move(loaded));
            });
        }).detach();
    }

    void LoadNow()
    {
        ui_portable::StatsData fresh;
        ui_portable::stats_load(fresh);
        ApplyLoaded(std::move(fresh));
    }

    void ApplyLoaded(ui_portable::StatsData loaded)
    {
        const std::string keep = selectedPath_;
        loading_ = false;
        data_ = std::move(loaded);
        BuildBookOrder();
        selectedBook_ = -1;
        if (!keep.empty()) {
            for (std::size_t i = 0; i < data_.books.size(); ++i) {
                if (data_.books[i].path == keep) { selectedBook_ = static_cast<int>(i); break; }
            }
        }
        if (selectedBook_ >= 0) {
            selectedPath_ = data_.books[static_cast<std::size_t>(selectedBook_)].path;
            if (loadedPath_ != selectedPath_) LoadChapters();
        } else if (page_ != kChapters) {
            if (!keep.empty()) { selectedPath_.clear(); loadedPath_.clear(); chapters_.clear(); chapterOrder_.clear(); }
        }
        if (page_ == kChapters) EnsureSelectedBook();
        RecalcLayout();
        Refresh(false);
    }

    void SetPage(int page)
    {
        page = NormalizePage(page);
        if (page == kChapters) EnsureSelectedBook();
        page_ = page;
        scroll_ = 0;
        dragThumb_ = false;
        hoverNav_ = hoverBtn_ = hoverSortCol_ = hoverRow_ = hoverChRow_ = -1;
        hoverScrollbar_ = false;
        RecalcLayout();
        Refresh(false);
    }

    void ReloadTheme() { Refresh(false); }

    void SetSortForTest(int col, bool desc)
    {
        if (col < ColTitle || col > ColLast) return;
        sortCol_ = col;
        sortDesc_ = desc;
        BuildBookOrder();
        RecalcLayout();
    }

    void OpenBookForTest(int orderIndex)
    {
        if (orderIndex < 0 || orderIndex >= static_cast<int>(order_.size())) return;
        SelectBook(order_[static_cast<std::size_t>(orderIndex)], true);
    }

    bool RenderForDump(wxDC& dc, int scroll_y)
    {
        dumpMode_ = true;
        hoverNav_ = hoverBtn_ = hoverSortCol_ = hoverRow_ = hoverChRow_ = -1;
        hoverScrollbar_ = false;
        RecalcLayout();
        scroll_ = std::clamp(scroll_y, 0, MaxScroll());
        RenderTo(dc);
        dumpMode_ = false;
        return true;
    }

    void RenderTo(wxDC& dc)
    {
        const wxSize sz = GetClientSize();
        const theme::ThemeTokens& t = theme::current();
        uikit::Canvas cv(dc);

        dc.SetBackground(wxBrush(Col(t.window_bg)));
        dc.Clear();

        DrawSidebar(cv, sz, t);
        DrawHeader(cv, dc, sz, t);
        if (page_ == kBooks || page_ == kChapters) DrawTableHeader(cv, sz, t);

        const int top = ContentTop();
        dc.SetClippingRegion(0, top, sz.x, std::max(0, sz.y - top));
        if (loading_) {
            DrawEmptyMessage(cv, U8(Tr("stats.loading", "正在统计…")), t);
        } else switch (page_) {
        case kOverview: DrawOverview(cv, t); break;
        case kBooks:    DrawBooks(cv, sz, t); break;
        case kRhythm:   DrawRhythm(cv, t); break;
        case kChapters: DrawChapters(cv, sz, t); break;
        default: break;
        }
        dc.DestroyClippingRegion();

        DrawScrollbar(cv, t);
    }

private:
    // ---------------- 几何 ----------------
    int S(int v) const
    {
        return static_cast<int>(v * (GetDPI().y > 0 ? GetDPI().y / 96.0 : 1.0) + 0.5);
    }
    int SidebarW() const { return S(198); }
    int HeaderH() const { return S(80); }
    int TableHeaderH() const { return S(36); }
    int BookRowH() const { return S(58); }
    int ChapterRowH() const { return S(44); }
    int ContentX() const { return SidebarW() + S(34); }
    int ContentW() const { return std::max(S(240), GetClientSize().x - ContentX() - S(28)); }
    int ContentTop() const
    {
        return HeaderH() + ((page_ == kBooks || page_ == kChapters) ? TableHeaderH() : 0);
    }
    int ViewH() const { return std::max(1, GetClientSize().y - ContentTop()); }
    int MaxScroll() const { return std::max(0, contentH_ - ViewH()); }

    int HeroH() const { return S(148); }
    int KpiH() const { return S(82); }
    int SecTitleH() const { return S(28); }
    int Chart7H() const { return S(176); }
    int TrendH() const { return S(146); }
    int HeatH() const { return S(204); }
    int HourH() const { return S(176); }

    void RecalcLayout()
    {
        int navTop = S(96);
        for (int i = 0; i < kNavCount; ++i) {
            navRects_[i] = wxRect(S(14), navTop + i * S(42), SidebarW() - S(28), S(38));
        }
        switch (page_) {
        case kOverview:
            contentH_ = S(8) + HeroH() + S(14) + KpiH() + S(22) + SecTitleH() + Chart7H() +
                        S(22) + SecTitleH() + TrendH() + S(28);
            break;
        case kRhythm:
            contentH_ = S(8) + SecTitleH() + HeatH() + S(22) + SecTitleH() + HourH() + S(28);
            break;
        case kBooks:
            contentH_ = S(4) + static_cast<int>(order_.size()) * BookRowH() + S(24);
            break;
        case kChapters:
            contentH_ = S(4) + static_cast<int>(chapterOrder_.size()) * ChapterRowH() + S(24);
            break;
        default: break;
        }
        scroll_ = std::clamp(scroll_, 0, MaxScroll());
    }

    int NavIndexForPage(int page) const
    {
        for (int i = 0; i < kNavCount; ++i) if (kNavOrder[i] == page) return i;
        return 0;
    }

    // ---------------- 数据 ----------------
    void BuildBookOrder()
    {
        order_.resize(data_.books.size());
        std::iota(order_.begin(), order_.end(), 0);
        auto cmpInt64 = [](int64_t a, int64_t b) { return a < b ? -1 : (a > b ? 1 : 0); };
        std::sort(order_.begin(), order_.end(), [&](int ia, int ib) {
            const ui_portable::BookStat& a = data_.books[static_cast<std::size_t>(ia)];
            const ui_portable::BookStat& b = data_.books[static_cast<std::size_t>(ib)];
            int c = 0;
            switch (sortCol_) {
            case ColTitle:
                c = wxString::FromUTF8(a.title).CmpNoCase(wxString::FromUTF8(b.title));
                break;
            case ColPct:
            case ColDur:   c = cmpInt64(a.totalSec, b.totalSec); break;
            case ColOpens: c = (a.openCount > b.openCount) - (a.openCount < b.openCount); break;
            case ColAvg:   c = cmpInt64(a.avgSessionSec, b.avgSessionSec); break;
            case ColLast:  c = cmpInt64(a.lastOpenUs, b.lastOpenUs); break;
            default:       c = cmpInt64(a.totalSec, b.totalSec); break;
            }
            if (c == 0) return ia < ib;
            return sortDesc_ ? c > 0 : c < 0;
        });
    }

    // 章节时长聚合同样走线程（20 万行实测 189 ms，单次点击也不该堵 UI）。
    void LoadChapters()
    {
        chapters_.clear();
        chapterOrder_.clear();
        maxChapterSec_ = 0;
        loadedPath_ = selectedPath_;
        if (selectedPath_.empty()) return;
        if (forceSync_) { LoadChaptersNow(selectedPath_); return; }
        const std::string path = selectedPath_;
        const std::string dir = ui_portable::resolve_data_dir();
        const int gen = chapterGate_.next();
        auto alive = alive_;
        std::thread([this, path, dir, gen, alive]() {
            std::vector<chapter_stats::ChapterDuration> list =
                chapter_stats::load_for_book(dir, path);
            if (!alive->load() || !wxTheApp) return;
            wxTheApp->CallAfter([this, path, gen, alive, list = std::move(list)]() mutable {
                if (!alive->load() || !chapterGate_.accept(gen)) return;
                loadedPath_ = path;
                chapters_ = std::move(list);
                maxChapterSec_ = 0;
                for (const auto& ch : chapters_) maxChapterSec_ = std::max(maxChapterSec_, ch.sec);
                BuildChapterOrder();
                RecalcLayout();
                Refresh(false);
            });
        }).detach();
    }

    void LoadChaptersNow(const std::string& path)
    {
        chapters_ = chapter_stats::load_for_book(ui_portable::resolve_data_dir(), path);
        maxChapterSec_ = 0;
        for (const auto& ch : chapters_) maxChapterSec_ = std::max(maxChapterSec_, ch.sec);
        BuildChapterOrder();
    }

    void BuildChapterOrder()
    {
        chapterOrder_.resize(chapters_.size());
        std::iota(chapterOrder_.begin(), chapterOrder_.end(), 0);
        std::sort(chapterOrder_.begin(), chapterOrder_.end(), [&](int ia, int ib) {
            const chapter_stats::ChapterDuration& a = chapters_[static_cast<std::size_t>(ia)];
            const chapter_stats::ChapterDuration& b = chapters_[static_cast<std::size_t>(ib)];
            int c = 0;
            switch (chSortCol_) {
            case 0:
                c = wxString::FromUTF8(ChapterTitle(a)).CmpNoCase(wxString::FromUTF8(ChapterTitle(b)));
                break;
            case 3:
                c = (a.fragments > b.fragments) - (a.fragments < b.fragments);
                break;
            case 1:
            case 2:
            default:
                c = (a.sec > b.sec) - (a.sec < b.sec);
                break;
            }
            if (c == 0) return ia < ib;
            return chSortDesc_ ? c > 0 : c < 0;
        });
    }

    std::string ChapterTitle(const chapter_stats::ChapterDuration& c) const
    {
        if (!c.title.empty()) return c.title;
        return Tr("stats.chapter.title_prefix", "第 ") + std::to_string(c.spineId + 1) +
               Tr("stats.chapter.title_suffix", " 章");
    }

    void EnsureSelectedBook()
    {
        if (data_.books.empty()) {
            selectedBook_ = -1;
            selectedPath_.clear();
            loadedPath_.clear();
            chapters_.clear();
            chapterOrder_.clear();
            maxChapterSec_ = 0;
            return;
        }
        int found = -1;
        if (!selectedPath_.empty()) {
            for (std::size_t i = 0; i < data_.books.size(); ++i) {
                if (data_.books[i].path == selectedPath_) { found = static_cast<int>(i); break; }
            }
        }
        if (found < 0 && ui_portable::g_host.active && ui_portable::g_host.active->book &&
            !ui_portable::g_host.active->homeActive) {
            const std::string activePath = ui_portable::g_host.active->book->get_book_path();
            if (!activePath.empty()) {
                for (std::size_t i = 0; i < data_.books.size(); ++i) {
                    if (data_.books[i].path == activePath) { found = static_cast<int>(i); break; }
                }
            }
        }
        if (found < 0 && !order_.empty()) found = order_[0];
        if (found < 0) found = 0;
        selectedBook_ = found;
        const std::string path = data_.books[static_cast<std::size_t>(found)].path;
        if (selectedPath_ != path) {
            selectedPath_ = path;
            loadedPath_.clear();
            chSortCol_ = 1;
            chSortDesc_ = true;
        }
        if (loadedPath_ != selectedPath_) LoadChapters();
    }

    void SelectBook(int idx, bool switchPage)
    {
        if (idx < 0 || idx >= static_cast<int>(data_.books.size())) return;
        selectedBook_ = idx;
        selectedPath_ = data_.books[static_cast<std::size_t>(idx)].path;
        loadedPath_.clear();
        chSortCol_ = 1;
        chSortDesc_ = true;
        LoadChapters();
        if (switchPage) SetPage(kChapters);
        else { scroll_ = 0; RecalcLayout(); Refresh(false); }
    }

    void SortBooksBy(int col)
    {
        if (col < ColTitle || col > ColLast) return;
        if (sortCol_ == col) sortDesc_ = !sortDesc_;
        else { sortCol_ = col; sortDesc_ = (col != ColTitle); }
        BuildBookOrder();
        selectedBook_ = -1;
        if (!selectedPath_.empty()) {
            for (std::size_t i = 0; i < data_.books.size(); ++i) {
                if (data_.books[i].path == selectedPath_) { selectedBook_ = static_cast<int>(i); break; }
            }
        }
        if (selectedBook_ < 0) selectedPath_.clear();
        scroll_ = 0;
        hoverRow_ = -1;
        Refresh(false);
    }

    void SortChaptersBy(int col)
    {
        if (col < 0 || col > 3) return;
        if (chSortCol_ == col) chSortDesc_ = !chSortDesc_;
        else { chSortCol_ = col; chSortDesc_ = (col != 0); }
        BuildChapterOrder();
        scroll_ = 0;
        hoverChRow_ = -1;
        Refresh(false);
    }

    void ScrollTo(int v)
    {
        v = std::clamp(v, 0, MaxScroll());
        if (v == scroll_) return;
        scroll_ = v;
        hoverRow_ = -1;
        hoverChRow_ = -1;
        Refresh(false);
    }

    // ---------------- 列布局 ----------------
    BookCols ComputeBookCols() const
    {
        BookCols bc;
        const int x = ContentX();
        const int W = ContentW();
        const int widths[7] = { 0, 0, S(58), S(98), S(72), S(86), S(96) };
        bool show[7] = {};
        for (int i = 2; i <= 6; ++i) show[i] = true;
        int fixed = 0;
        for (int i = 2; i <= 6; ++i) fixed += widths[i];
        const int hideOrder[4] = { ColAvg, ColOpens, ColPct, ColLast };
        for (int hidx : hideOrder) {
            if (S(32) + fixed + S(156) <= W) break;
            if (show[hidx]) { show[hidx] = false; fixed -= widths[hidx]; }
        }
        int cx = x + W - fixed;
        for (int i = 2; i <= 6; ++i) {
            if (!show[i]) continue;
            bc.c[i].shown = true;
            bc.c[i].x = cx;
            bc.c[i].w = widths[i];
            cx += widths[i];
        }
        bc.rankX = x + S(6);
        bc.titleX = x + S(32);
        const int numStart = x + W - fixed;
        bc.titleW = std::max(S(60), numStart - bc.titleX - (fixed > 0 ? S(8) : 0));
        return bc;
    }

    ChCols ComputeChCols() const
    {
        ChCols cc;
        const int x = ContentX();
        const int W = ContentW();
        const int widths[4] = { 0, S(102), S(60), S(90) };
        bool show[4] = { true, true, true, true };
        int fixed = widths[1] + widths[2] + widths[3];
        const int hideOrder[2] = { 3, 2 };
        for (int hidx : hideOrder) {
            if (fixed + S(112) <= W) break;
            if (show[hidx]) { show[hidx] = false; fixed -= widths[hidx]; }
        }
        int cx = x + W - fixed;
        cc.c[0].shown = true;
        cc.c[0].x = x;
        for (int i = 1; i <= 3; ++i) {
            if (!show[i]) continue;
            cc.c[i].shown = true;
            cc.c[i].x = cx;
            cc.c[i].w = widths[i];
            cx += widths[i];
        }
        cc.c[0].w = std::max(S(72), (x + W - fixed) - x - (fixed > 0 ? S(8) : 0));
        return cc;
    }

    // ---------------- 绘制辅助 ----------------
    int TextTop(uikit::Canvas& cv, int cy, const wxFont& f)
    {
        return cy - cv.Measure(wxT("Ag"), f).y / 2;
    }

    void DrawRight(uikit::Canvas& cv, const wxString& s, int right, int cy,
                   const wxFont& f, const wxColour& c)
    {
        const int w = cv.Measure(s, f).x;
        cv.Text(s, right - w, TextTop(cv, cy, f), f, c);
    }

    void DrawSortCaret(uikit::Canvas& cv, int cx, int cy, bool desc, const wxColour& c)
    {
        const int w = S(4), h = S(3);
        if (desc) {
            cv.Line(cx - w, cy - h / 2, cx, cy + h / 2, c, 1.5);
            cv.Line(cx, cy + h / 2, cx + w, cy - h / 2, c, 1.5);
        } else {
            cv.Line(cx - w, cy + h / 2, cx, cy - h / 2, c, 1.5);
            cv.Line(cx, cy - h / 2, cx + w, cy + h / 2, c, 1.5);
        }
    }

    void DrawLeftArrow(uikit::Canvas& cv, int x, int cy, const wxColour& c)
    {
        const int w = S(5), h = S(4);
        cv.Line(x + w, cy - h, x, cy, c, 1.5);
        cv.Line(x, cy, x + w, cy + h, c, 1.5);
    }

    void DrawCard(uikit::Canvas& cv, const wxRect& r, const theme::ThemeTokens& t)
    {
        cv.Round(r, S(10), Col(t.status_bg));
        cv.RoundStroke(r, S(10), Col(t.border), 1.0);
    }

    void DrawSectionTitle(uikit::Canvas& cv, int x, int y, const std::string& label,
                          const theme::ThemeTokens& t)
    {
        cv.Circle(x + S(3), y + S(14), S(2.5), Col(t.accent));
        cv.Text(U8(label), x + S(14), y + S(4), uikit::Font(10, true), Col(t.text_secondary));
    }

    void DrawEmptyMessage(uikit::Canvas& cv, const wxString& text,
                          const theme::ThemeTokens& t)
    {
        const wxFont f = uikit::Font(10.5);
        const wxSize m = cv.Measure(text, f);
        const int cx = ContentX() + ContentW() / 2;
        const int cy = ContentTop() + ViewH() / 2 - S(20);
        cv.Text(text, cx - m.x / 2, cy - m.y / 2, f, Col(t.text_secondary));
    }

    // ---------------- 顶栏 / 侧栏 ----------------
    void DrawSidebar(uikit::Canvas& cv, const wxSize& sz, const theme::ThemeTokens& t)
    {
        const int w = SidebarW();
        cv.Rect(wxRect(0, 0, w, sz.y), Col(t.window_bg));
        cv.Line(w - 1, 0, w - 1, sz.y, Col(t.border), 1.0);

        // 字标：accent 书脊条 + 文字（不使用应用图标，图标只出现在标题栏）。
        cv.Round(wxRect(S(22), S(26), S(4), S(34)), S(2), Col(t.accent));
        cv.Text(wxT("SimpleReader"), S(36), S(22), uikit::Font(13.5, true), Col(t.text_primary));
        cv.Text(U8(Tr("stats.title", "阅读统计")), S(36), S(48), uikit::Font(9.5),
                Col(t.text_secondary));

        for (int i = 0; i < kNavCount; ++i) {
            const wxRect& r = navRects_[i];
            const bool sel = page_ == kNavOrder[i];
            const bool hot = (i == hoverNav_) && !sel;
            if (sel) {
                cv.Round(r, S(8), Col(t.accent_soft));
                cv.Round(wxRect(r.x + S(3), r.y + S(9), S(3), r.height - S(18)), S(2), Col(t.accent));
            } else if (hot) {
                cv.Round(r, S(8), Col(t.hover_bg));
            }
            const wxFont f = uikit::Font(11, sel);
            const wxSize m = cv.Measure(U8(Tr(kNavKeys[i], kNavDefs[i])), f);
            cv.Text(U8(Tr(kNavKeys[i], kNavDefs[i])), r.x + S(18), r.y + (r.height - m.y) / 2, f,
                    Col(sel ? t.text_primary : t.text_secondary));
        }
    }

    void DrawHeader(uikit::Canvas& cv, wxDC& dc, const wxSize& sz, const theme::ThemeTokens& t)
    {
        const wxFont bf = uikit::Font(10);
        const int bh = S(30), by = S(24);
        int right = sz.x - S(24);

        const wxString mdLabel = U8(Tr("stats.export.md", "导出 Markdown"));
        const wxString csvLabel = U8(Tr("stats.export.csv", "导出 CSV"));
        const wxString backLabel = U8(Tr("stats.nav.books", "书目"));

        btnMd_ = wxRect(right - std::max(S(64), cv.Measure(mdLabel, bf).x + S(24)), by,
                        std::max(S(64), cv.Measure(mdLabel, bf).x + S(24)), bh);
        right = btnMd_.x - S(8);
        btnCsv_ = wxRect(right - std::max(S(62), cv.Measure(csvLabel, bf).x + S(24)), by,
                         std::max(S(62), cv.Measure(csvLabel, bf).x + S(24)), bh);
        right = btnCsv_.x - S(8);
        if (page_ == kChapters) {
            const int bw = cv.Measure(backLabel, bf).x + S(40);
            btnBack_ = wxRect(right - bw, by, bw, bh);
            right = btnBack_.x - S(8);
        } else {
            btnBack_ = wxRect();
        }

        wxString title;
        wxString sub;
        if (page_ == kChapters && selectedBook_ >= 0 &&
            selectedBook_ < static_cast<int>(data_.books.size())) {
            const ui_portable::BookStat& b = data_.books[static_cast<std::size_t>(selectedBook_)];
            title = U8(b.title.empty() ? Tr("stats.book.unknown", "（未知书名）") : b.title);
            std::string meta;
            if (!b.author.empty()) meta = b.author;
            auto addMeta = [&](const std::string& s) {
                if (s.empty()) return;
                if (!meta.empty()) meta += " · ";
                meta += s;
            };
            addMeta(ui_portable::stats_fmt_duration(b.totalSec));
            // S2：books.first_open_us 的读点（原先写了没人读）。
            if (b.firstOpenUs > 0) {
                const std::string firstDate = ui_portable::stats_fmt_date(b.firstOpenUs);
                if (!firstDate.empty())
                    addMeta(Tr("stats.book.first_open", "首次 ") + firstDate);
            }
            addMeta(ui_portable::stats_fmt_relative(b.lastOpenUs, data_.todayNum));
            sub = meta.empty() ? U8(Tr("stats.chapters.select_hint", "在书目页选择一本书查看章节"))
                               : U8(meta);
        } else {
            switch (page_) {
            case kOverview:
                title = U8(Tr("stats.nav.overview", "概览"));
                sub = U8(Tr("stats.subtitle", "阅读足迹与习惯一览"));
                break;
            case kBooks:
                title = U8(Tr("stats.nav.books", "书目"));
                sub = U8(Tr("stats.books.hint", "点击表头排序 · 点击书目查看章节"));
                break;
            case kRhythm:
                title = U8(Tr("stats.nav.rhythm", "阅读节律"));
                sub = U8(Tr("stats.rhythm.hint", "阅读日历与时段分布"));
                break;
            case kChapters:
            default:
                title = U8(Tr("stats.nav.chapters", "章节"));
                sub = U8(Tr("stats.chapters.select_hint", "在书目页选择一本书查看章节"));
                break;
            }
        }

        const int btnLeft = btnBack_.IsEmpty() ? (btnCsv_.IsEmpty() ? sz.x - S(24) : btnCsv_.x) : btnBack_.x;
        const int maxW = std::max(S(80), btnLeft - S(16) - ContentX());
        const wxFont tf = uikit::Font(18, true);
        const wxFont sf = uikit::Font(9.5);
        cv.Text(uikit::Ellipsize(cv, title, tf, maxW), ContentX(), S(20), tf, Col(t.text_primary));
        cv.Text(uikit::Ellipsize(cv, sub, sf, maxW), ContentX(), S(52), sf, Col(t.text_secondary));
        cv.Line(SidebarW(), HeaderH() - 1, sz.x, HeaderH() - 1, Col(t.border), 1.0);

        auto drawBtn = [&](const wxRect& r, int id, const wxString& label, bool arrow) {
            if (r.IsEmpty()) return;
            const bool hot = hoverBtn_ == id;
            cv.Round(r, S(15), Col(hot ? t.hover_bg : t.window_bg));
            cv.RoundStroke(r, S(15), Col(hot ? t.accent : t.border), 1.0);
            const int cy = r.y + r.height / 2;
            const wxColour fg = Col(hot ? t.text_primary : t.text_secondary);
            int tx = r.x + S(12);
            if (arrow) {
                DrawLeftArrow(cv, r.x + S(13), cy, fg);
                tx = r.x + S(24);
            }
            cv.Text(label, tx, TextTop(cv, cy, bf), bf, fg);
        };
        drawBtn(btnBack_, BtnBack, backLabel, true);
        drawBtn(btnCsv_, BtnCsv, csvLabel, false);
        drawBtn(btnMd_, BtnMd, mdLabel, false);
    }

    void DrawTableHeader(uikit::Canvas& cv, const wxSize& sz, const theme::ThemeTokens& t)
    {
        const int y = HeaderH();
        const int h = TableHeaderH();
        cv.Rect(wxRect(SidebarW(), y, sz.x - SidebarW(), h), Col(t.window_bg));
        cv.Line(ContentX(), y + h - 1, ContentX() + ContentW(), y + h - 1, Col(t.border), 1.0);

        const wxFont hf = uikit::Font(9.5, false);
        const int cy = y + h / 2;

        if (page_ == kBooks) {
            bookCols_ = ComputeBookCols();
            const BookCols& bc = bookCols_;
            auto cell = [&](const wxString& label, int x, int w, int colId, bool rightAlign) {
                const bool active = sortCol_ == colId;
                const bool hot = hoverSortCol_ == colId;
                const wxFont f = uikit::Font(9.5, active);
                const wxColour c = Col(active ? t.text_primary : (hot ? t.accent : t.text_secondary));
                const int tw = cv.Measure(label, f).x;
                const int ty = TextTop(cv, cy, f);
                if (rightAlign) {
                    const int rx = x + w - S(4);
                    const int tx = rx - tw - (active ? S(15) : 0);
                    cv.Text(label, tx, ty, f, c);
                    if (active) DrawSortCaret(cv, rx - S(5), cy, sortDesc_, c);
                } else {
                    cv.Text(label, x, ty, f, c);
                    if (active) DrawSortCaret(cv, x + tw + S(10), cy, sortDesc_, c);
                }
            };
            cv.Text(wxT("#"), bc.rankX, TextTop(cv, cy, hf), hf, Col(t.text_secondary));
            cell(U8(Tr("stats.books.col.book", "书目")), bc.titleX, 0, ColTitle, false);
            if (bc.c[ColPct].shown) cell(U8(Tr("stats.books.col.pct", "占比")), bc.c[ColPct].x, bc.c[ColPct].w, ColPct, true);
            if (bc.c[ColDur].shown) cell(U8(Tr("stats.books.col.dur", "时长")), bc.c[ColDur].x, bc.c[ColDur].w, ColDur, true);
            if (bc.c[ColOpens].shown) cell(U8(Tr("stats.books.col.opens", "开书次数")), bc.c[ColOpens].x, bc.c[ColOpens].w, ColOpens, true);
            if (bc.c[ColAvg].shown) cell(U8(Tr("stats.books.col.avg", "均单次")), bc.c[ColAvg].x, bc.c[ColAvg].w, ColAvg, true);
            if (bc.c[ColLast].shown) cell(U8(Tr("stats.books.col.last", "最后阅读")), bc.c[ColLast].x, bc.c[ColLast].w, ColLast, true);
        } else if (page_ == kChapters) {
            chCols_ = ComputeChCols();
            const ChCols& cc = chCols_;
            auto cell = [&](const wxString& label, int x, int w, int colId, bool rightAlign) {
                const bool active = chSortCol_ == colId;
                const bool hot = hoverSortCol_ == colId;
                const wxFont f = uikit::Font(9.5, active);
                const wxColour c = Col(active ? t.text_primary : (hot ? t.accent : t.text_secondary));
                const int tw = cv.Measure(label, f).x;
                const int ty = TextTop(cv, cy, f);
                if (rightAlign) {
                    const int rx = x + w - S(4);
                    const int tx = rx - tw - (active ? S(15) : 0);
                    cv.Text(label, tx, ty, f, c);
                    if (active) DrawSortCaret(cv, rx - S(5), cy, chSortDesc_, c);
                } else {
                    cv.Text(label, x, ty, f, c);
                    if (active) DrawSortCaret(cv, x + tw + S(10), cy, chSortDesc_, c);
                }
            };
            cell(U8(Tr("stats.chapter.col.title", "章节")), cc.c[0].x, 0, 0, false);
            if (cc.c[1].shown) cell(U8(Tr("stats.chapter.col.dur", "阅读时长")), cc.c[1].x, cc.c[1].w, 1, true);
            if (cc.c[2].shown) cell(U8(Tr("stats.chapter.col.pct", "占比")), cc.c[2].x, cc.c[2].w, 2, true);
            if (cc.c[3].shown) cell(U8(Tr("stats.chapter.col.frag", "会话段数")), cc.c[3].x, cc.c[3].w, 3, true);
        }
    }

    // ---------------- 概览 ----------------
    void DrawBar(uikit::Canvas& cv, int cx, int baseline, int bw, int h, const wxColour& fill)
    {
        if (h <= 0) return;
        const double rad = std::min<double>(S(3), std::max(0.0, h / 2.0));
        cv.Round(wxRect(cx - bw / 2, baseline - h, bw, h), rad, fill);
    }

    void DrawChart7(uikit::Canvas& cv, const wxRect& card, const theme::ThemeTokens& t)
    {
        DrawCard(cv, card, t);
        double maxV = 0.0;
        for (int i = 0; i < 7; ++i) maxV = std::max(maxV, data_.day7Sec[i]);
        const wxFont lf = uikit::Font(9);
        const wxFont vf = uikit::Font(9);
        if (!data_.timeOk || maxV <= 0.0) {
            const wxString msg = U8(Tr(!data_.timeOk ? "stats.chart.no_db" : "stats.chart.empty",
                                       "近 7 日暂无阅读记录"));
            const wxSize m = cv.Measure(msg, lf);
            cv.Text(msg, card.x + (card.width - m.x) / 2, card.y + (card.height - m.y) / 2, lf,
                    Col(t.text_secondary));
            return;
        }
        const int padX = S(22);
        const int plotX = card.x + padX;
        const int plotW = card.width - padX * 2;
        const int labelH = S(14);
        const int bottomLabel = S(22);
        const int topPad = S(14);
        const int baseline = card.y + card.height - bottomLabel - S(8);
        const int plotH = std::max(S(20), baseline - card.y - topPad - labelH);
        const int slot = plotW / 7;
        const int bw = std::max(S(6), std::min(S(34), slot - S(12)));
        cv.Line(plotX, baseline, plotX + plotW, baseline, Col(t.border), 1.0);
        for (int i = 0; i < 7; ++i) {
            const int cx = plotX + slot * i + slot / 2;
            const double v = std::max(0.0, data_.day7Sec[i]);
            int h = maxV > 0 ? static_cast<int>(std::lround(v / maxV * plotH)) : 0;
            if (v > 0 && h < S(3)) h = S(3);
            if (h > 0) {
                DrawBar(cv, cx, baseline, bw, h, Col(t.accent));
                const wxString val = U8(ui_portable::stats_fmt_short(v));
                const int vw = cv.Measure(val, vf).x;
                cv.Text(val, cx - vw / 2, baseline - h - S(14), vf, Col(t.text_secondary));
            } else {
                cv.Round(wxRect(cx - bw / 2, baseline - S(2), bw, S(2)), S(1), Col(t.track_bg));
            }
            const wxString lab = U8(data_.day7Label[i].empty()
                ? (i == 6 ? Tr("stats.day.today", "今天") : std::string()) : data_.day7Label[i]);
            const int lw = cv.Measure(lab, lf).x;
            cv.Text(lab, cx - lw / 2, baseline + S(6), lf, Col(t.text_secondary));
        }
    }

    void DrawTrend30(uikit::Canvas& cv, const wxRect& card, const theme::ThemeTokens& t)
    {
        DrawCard(cv, card, t);
        const int n = static_cast<int>(data_.last30.size());
        double maxV = 0.0;
        for (const auto& b : data_.last30) maxV = std::max(maxV, static_cast<double>(b.us) / 1e6);
        const wxFont lf = uikit::Font(9);
        if (!data_.timeOk || n == 0 || maxV <= 0.0) {
            const wxString msg = U8(Tr("stats.chart.empty_generic", "暂无阅读记录"));
            const wxSize m = cv.Measure(msg, lf);
            cv.Text(msg, card.x + (card.width - m.x) / 2, card.y + (card.height - m.y) / 2, lf,
                    Col(t.text_secondary));
            return;
        }
        const int padX = S(20);
        const int plotX = card.x + padX;
        const int plotW = card.width - padX * 2;
        const int baseline = card.y + card.height - S(26);
        const int plotH = std::max(S(20), baseline - card.y - S(14));
        const int slot = std::max(1, plotW / std::max(1, n));
        const int bw = std::max(S(2), std::min(S(12), slot - S(3)));
        cv.Line(plotX, baseline, plotX + plotW, baseline, Col(t.border), 1.0);
        for (int i = 0; i < n; ++i) {
            const double v = static_cast<double>(data_.last30[static_cast<std::size_t>(i)].us) / 1e6;
            int h = maxV > 0 ? static_cast<int>(std::lround(v / maxV * plotH)) : 0;
            if (v > 0 && h < S(2)) h = S(2);
            const int cx = plotX + slot * i + slot / 2;
            if (h > 0) DrawBar(cv, cx, baseline, bw, h, Col(t.accent));
            else cv.Round(wxRect(cx - std::max(1, bw / 2), baseline - S(2), std::max(1, bw), S(2)),
                          S(1), Col(t.track_bg));
        }
        auto labAt = [&](int idx, const std::string& text, bool rightAlign) {
            if (text.empty() || idx < 0 || idx >= n) return;
            const wxString s = U8(text);
            const int cx = plotX + slot * idx + slot / 2;
            const int w = cv.Measure(s, lf).x;
            cv.Text(s, rightAlign ? cx - w : cx - w / 2, baseline + S(7), lf, Col(t.text_secondary));
        };
        labAt(0, Tr("stats.trend.start", "30 天前"), false);
        labAt(n / 2, Tr("stats.trend.mid", "15 天前"), false);
        labAt(n - 1, Tr("stats.day.today", "今天"), true);
    }

    void DrawOverview(uikit::Canvas& cv, const theme::ThemeTokens& t)
    {
        const int x = ContentX();
        const int w = ContentW();
        int y = HeaderH() + S(8) - scroll_;

        // 主卡：总时长 + 右侧 2x2 指标。
        const wxRect hero(x, y, w, HeroH());
        DrawCard(cv, hero, t);
        cv.Round(wxRect(hero.x, hero.y + S(14), S(3), hero.height - S(28)), S(1.5), Col(t.accent));

        const int leftX = hero.x + S(24);
        const int leftW = std::max(S(120), static_cast<int>(w * 0.46) - S(28));
        cv.Text(U8(Tr("stats.overview.total", "总阅读时长")), leftX, hero.y + S(18),
                uikit::Font(10), Col(t.text_secondary));
        const wxFont bigF = uikit::Font(25, true);
        cv.Text(uikit::Ellipsize(cv, U8(ui_portable::stats_fmt_duration(data_.totalSec)), bigF, leftW),
                leftX, hero.y + S(40), bigF, Col(t.text_primary));
        const std::string heroSub =
            Tr("stats.overview.streak", "连续阅读") + " " + std::to_string(data_.streak) +
            Tr("stats.summary.streak_unit", " 天");
        cv.Text(uikit::Ellipsize(cv, U8(heroSub), uikit::Font(9.5), leftW), leftX, hero.y + S(110),
                uikit::Font(9.5), Col(t.text_secondary));

        const int panelX = hero.x + static_cast<int>(w * 0.52);
        const int panelW = hero.x + w - S(18) - panelX;
        if (panelW > S(160)) {
            cv.Line(panelX - S(8), hero.y + S(20), panelX - S(8), hero.y + hero.height - S(20),
                    Col(t.border), 1.0);
            const int midY = hero.y + hero.height / 2;
            cv.Line(panelX + S(8), midY, hero.x + w - S(20), midY, Col(t.border), 1.0);
            const int cellW = panelW / 2;
            const std::string weekVal =
                std::to_string(data_.streak) + Tr("stats.summary.streak_unit", " 天");
            const std::string vals[4] = {
                ui_portable::stats_fmt_duration(data_.todaySec),
                ui_portable::stats_fmt_duration(data_.weekTotalSec),
                ui_portable::stats_fmt_duration(data_.monthSec),
                weekVal,
            };
            const char* labKeys[4] = {
                "stats.overview.today", "stats.overview.week", "stats.overview.month", "stats.overview.streak" };
            const char* labDefs[4] = { "今日", "本周", "本月", "连续阅读" };
            for (int i = 0; i < 4; ++i) {
                const int cx = panelX + (i % 2) * cellW;
                const int cy = hero.y + (i / 2) * (hero.height / 2);
                cv.Text(U8(Tr(labKeys[i], labDefs[i])), cx + S(8), cy + S(16),
                        uikit::Font(9), Col(t.text_secondary));
                cv.Text(uikit::Ellipsize(cv, U8(vals[i]), uikit::Font(13, true), cellW - S(16)), cx + S(8), cy + S(36),
                        uikit::Font(13, true), Col(t.text_primary));
            }
        }

        // KPI 三卡。
        y += HeroH() + S(14);
        const int gap = S(12);
        const int kw = (w - gap * 2) / 3;
        const std::string kpiVals[3] = {
            ui_portable::stats_fmt_duration(data_.dayAvgSec),
            std::to_string(data_.bookCount) + " " + Tr("home.unit.books", "本"),
            ui_portable::stats_fmt_duration(data_.longestSessionSec),
        };
        const char* kpiKeys[3] = { "stats.overview.day_avg", "stats.overview.books", "stats.overview.longest" };
        const char* kpiDefs[3] = { "日均", "累计书目", "最长单次" };
        for (int i = 0; i < 3; ++i) {
            const wxRect r(x + i * (kw + gap), y, kw, KpiH());
            DrawCard(cv, r, t);
            cv.Text(U8(Tr(kpiKeys[i], kpiDefs[i])), r.x + S(16), r.y + S(14),
                    uikit::Font(9), Col(t.text_secondary));
            cv.Text(uikit::Ellipsize(cv, U8(kpiVals[i]), uikit::Font(14, true), r.width - S(32)), r.x + S(16),
                    r.y + S(36), uikit::Font(14, true), Col(t.text_primary));
        }

        // 近 7 日。
        y += KpiH() + S(22);
        DrawSectionTitle(cv, x, y, Tr("stats.chart.title", "近 7 日每日阅读时长"), t);
        y += SecTitleH();
        DrawChart7(cv, wxRect(x, y, w, Chart7H()), t);

        // 近 30 天。
        y += Chart7H() + S(22);
        DrawSectionTitle(cv, x, y, Tr("stats.trend.title", "近 30 天阅读趋势"), t);
        y += SecTitleH();
        DrawTrend30(cv, wxRect(x, y, w, TrendH()), t);
    }

    // ---------------- 书目 ----------------
    void DrawBooks(uikit::Canvas& cv, const wxSize& sz, const theme::ThemeTokens& t)
    {
        const std::size_t n = order_.size();
        if (n == 0) {
            const std::string key = data_.booksOk ? "stats.books.empty_hint" : "stats.books.empty";
            const std::string def = data_.booksOk ? "还没有阅读记录，打开一本书开始记录吧" : "（Books.db 无记录或不可读）";
            DrawEmptyMessage(cv, U8(Tr(key.c_str(), def.c_str())), t);
            return;
        }
        if (bookCols_.titleW <= 0) bookCols_ = ComputeBookCols();
        const BookCols& bc = bookCols_;
        const int rowH = BookRowH();
        const int top = ContentTop();
        const int first = std::max(0, (scroll_ - S(4)) / rowH);
        const int last = std::min(static_cast<int>(n) - 1, (scroll_ + ViewH()) / rowH + 1);
        int64_t maxSec = 1;
        for (const auto& b : data_.books) maxSec = std::max(maxSec, b.totalSec);

        const wxFont titleF = uikit::Font(11);
        const wxFont metaF = uikit::Font(9);
        const wxFont numF = uikit::Font(10);
        const wxFont rankF = uikit::Font(9.5, true);

        for (int i = first; i <= last; ++i) {
            const int rowTop = top + S(4) + i * rowH - scroll_;
            const int rowBottom = rowTop + rowH;
            if (rowBottom < top || rowTop > sz.y) continue;
            const ui_portable::BookStat& b = data_.books[static_cast<std::size_t>(order_[static_cast<std::size_t>(i)])];
            const int rowCx = ContentX();
            const int rowCw = ContentW();

            if (i == hoverRow_) {
                cv.Round(wxRect(rowCx, rowTop + S(1), rowCw, rowH - S(3)), S(8), Col(t.hover_bg));
            }

            const int titleTop = rowTop + S(9);
            const int cyTitle = rowTop + S(18);
            cv.Text(wxString::Format(wxT("%d"), i + 1), bc.rankX, TextTop(cv, cyTitle + S(1), rankF),
                    rankF, Col(t.text_secondary));

            const wxString title = U8(b.title.empty() ? Tr("stats.book.unknown", "（未知书名）") : b.title);
            cv.Text(uikit::Ellipsize(cv, title, titleF, bc.titleW), bc.titleX, titleTop, titleF,
                    Col(t.text_primary));

            std::string meta;
            if (!b.author.empty()) meta = b.author;
            if (b.totalWords > 0) {
                if (!meta.empty()) meta += " · ";
                meta += std::to_string(b.totalWords) + " " + Tr("stats.book.words_unit", "字");
            }
            if (b.orphan) {
                if (!meta.empty()) meta += " · ";
                meta += Tr("stats.book.orphan", "已删除");
            }
            if (!meta.empty()) {
                cv.Text(uikit::Ellipsize(cv, U8(meta), metaF, bc.titleW), bc.titleX, rowTop + S(27),
                        metaF, Col(t.text_secondary));
            }

            const int pct = maxSec > 0 ? static_cast<int>(b.totalSec * 100 / maxSec + 0.5) : 0;
            const int meterY = rowTop + S(46);
            const int meterW = std::max(S(20), bc.titleW - S(8));
            cv.Round(wxRect(bc.titleX, meterY, meterW, S(3)), S(1.5), Col(t.track_bg));
            if (pct > 0) {
                const int fillW = std::max(S(2), static_cast<int>(meterW * std::min(100, pct) / 100.0 + 0.5));
                cv.Round(wxRect(bc.titleX, meterY, fillW, S(3)), S(1.5), Col(t.accent));
            }

            const int cy = rowTop + S(25);
            if (bc.c[ColPct].shown) {
                DrawRight(cv, wxString::Format(wxT("%d%%"), pct), bc.c[ColPct].x + bc.c[ColPct].w - S(4),
                          cy, numF, Col(t.text_secondary));
            }
            if (bc.c[ColDur].shown) {
                DrawRight(cv, U8(ui_portable::stats_fmt_duration(b.totalSec)),
                          bc.c[ColDur].x + bc.c[ColDur].w - S(4), cy, numF, Col(t.text_primary));
            }
            if (bc.c[ColOpens].shown) {
                DrawRight(cv, wxString::Format(wxT("×%d"), b.openCount),
                          bc.c[ColOpens].x + bc.c[ColOpens].w - S(4), cy, numF, Col(t.text_secondary));
            }
            if (bc.c[ColAvg].shown) {
                DrawRight(cv, U8(ui_portable::stats_fmt_duration(b.avgSessionSec)),
                          bc.c[ColAvg].x + bc.c[ColAvg].w - S(4), cy, numF, Col(t.text_secondary));
            }
            if (bc.c[ColLast].shown) {
                DrawRight(cv, U8(ui_portable::stats_fmt_relative(b.lastOpenUs, data_.todayNum)),
                          bc.c[ColLast].x + bc.c[ColLast].w - S(4), cy, numF, Col(t.text_secondary));
            }

            cv.Line(rowCx, rowBottom - 1, rowCx + rowCw, rowBottom - 1, Col(t.border), 1.0);
        }
    }

    // ---------------- 章节 ----------------
    void DrawChapters(uikit::Canvas& cv, const wxSize& sz, const theme::ThemeTokens& t)
    {
        if (selectedBook_ < 0 || selectedBook_ >= static_cast<int>(data_.books.size())) {
            DrawEmptyMessage(cv, U8(Tr("stats.chapters.select_hint", "在书目页选择一本书查看章节")), t);
            return;
        }
        if (chapters_.empty()) {
            DrawEmptyMessage(cv, U8(Tr("stats.chapter.empty_book", "还没有章节阅读记录")), t);
            return;
        }
        if (chCols_.c[0].w <= 0) chCols_ = ComputeChCols();
        const ChCols& cc = chCols_;
        const int rowH = ChapterRowH();
        const int top = ContentTop();
        const int first = std::max(0, (scroll_ - S(4)) / rowH);
        const int last = std::min(static_cast<int>(chapterOrder_.size()) - 1, (scroll_ + ViewH()) / rowH + 1);
        const wxFont titleF = uikit::Font(10.5);
        const wxFont numF = uikit::Font(10);

        for (int i = first; i <= last; ++i) {
            const int rowTop = top + S(4) + i * rowH - scroll_;
            const int rowBottom = rowTop + rowH;
            if (rowBottom < top || rowTop > sz.y) continue;
            const chapter_stats::ChapterDuration& ch =
                chapters_[static_cast<std::size_t>(chapterOrder_[static_cast<std::size_t>(i)])];
            const int rowCx = ContentX();
            const int rowCw = ContentW();
            if (i == hoverChRow_) {
                cv.Round(wxRect(rowCx, rowTop + S(1), rowCw, rowH - S(3)), S(8), Col(t.hover_bg));
            }
            const int cy = rowTop + rowH / 2;
            cv.Text(uikit::Ellipsize(cv, U8(ChapterTitle(ch)), titleF, cc.c[0].w), cc.c[0].x,
                    TextTop(cv, cy, titleF), titleF, Col(t.text_primary));
            const int pct = maxChapterSec_ > 0
                ? static_cast<int>(ch.sec * 100 / maxChapterSec_ + 0.5) : 0;
            if (cc.c[1].shown) {
                DrawRight(cv, U8(ui_portable::stats_fmt_duration(ch.sec)), cc.c[1].x + cc.c[1].w - S(4),
                          cy, numF, Col(t.text_primary));
            }
            if (cc.c[2].shown) {
                DrawRight(cv, wxString::Format(wxT("%d%%"), pct), cc.c[2].x + cc.c[2].w - S(4),
                          cy, numF, Col(t.text_secondary));
            }
            if (cc.c[3].shown) {
                DrawRight(cv, wxString::Format(wxT("%lld"), static_cast<long long>(ch.fragments)),
                          cc.c[3].x + cc.c[3].w - S(4), cy, numF, Col(t.text_secondary));
            }
            cv.Line(rowCx, rowBottom - 1, rowCx + rowCw, rowBottom - 1, Col(t.border), 1.0);
        }
    }

    // ---------------- 阅读节律 ----------------
    void DrawHeatmap(uikit::Canvas& cv, const wxRect& card, const theme::ThemeTokens& t)
    {
        DrawCard(cv, card, t);
        const wxFont lf = uikit::Font(9);
        const int today = data_.todayNum != 0
            ? static_cast<int>(data_.todayNum)
            : static_cast<int>(ui_portable::stats_day_num(ui_portable::stats_now_us()));
        int64_t maxUs = 0;
        for (const auto& d : data_.heatDays) maxUs = std::max(maxUs, d.us);

        const int cell = S(17), gap = S(3);
        const int gridW = 18 * cell + 17 * gap;
        const int gridH = 7 * cell + 6 * gap;
        const int gx = card.x + std::max(S(18), (card.width - gridW) / 2);
        const int gy = card.y + S(16);

        // 近 120 天映射：按 dayNum 二分（heatDays 旧 → 新，字段为 dayNum/us）。
        const std::vector<ui_portable::StatsDayBucket>& days = data_.heatDays;
        auto mix8 = [](const ColorRGBA8& a, const ColorRGBA8& b, int pctB) {
            auto f = [&](uint8_t x, uint8_t y) {
                return static_cast<uint8_t>((static_cast<int>(x) * (100 - pctB) +
                                             static_cast<int>(y) * pctB) / 100.0 + 0.5);
            };
            return ColorRGBA8(255, f(a.r, b.r), f(a.g, b.g), f(a.b, b.b));
        };
        const ColorRGBA8 base = mix8(t.window_bg, t.border, 32);
        for (int i = 0; i < 120; ++i) {
            const int64_t dayNum = static_cast<int64_t>(today) - (119 - i);
            const int col = i / 7;
            const int row = static_cast<int>(((dayNum % 7) + 7) % 7);
            int64_t us = 0;
            auto it = std::lower_bound(days.begin(), days.end(), dayNum,
                [](const ui_portable::StatsDayBucket& a, int64_t v) { return a.dayNum < v; });
            if (it != days.end() && it->dayNum == dayNum) us = it->us;
            ColorRGBA8 fill = base;
            if (us > 0 && maxUs > 0) {
                const double ratio = static_cast<double>(us) / static_cast<double>(maxUs);
                const int lvl = std::clamp(1 + static_cast<int>(ratio * 3.999), 1, 4);
                static const int kMix[5] = { 0, 32, 54, 78, 100 };
                fill = mix8(base, t.accent, kMix[lvl]);
            }
            const wxRect r(gx + col * (cell + gap), gy + row * (cell + gap), cell, cell);
            cv.Round(r, S(4), Col(fill));
        }

        // 图例：少 [■ ■ ■ ■] 多。
        const int legendY = card.y + card.height - S(26);
        const wxString less = U8(Tr("stats.heat.less", "少"));
        const wxString more = U8(Tr("stats.heat.more", "多"));
        const int sw = S(10), sgap = S(3);
        const int totalW = cv.Measure(less, lf).x + S(8) + 5 * sw + 4 * sgap + S(8) + cv.Measure(more, lf).x;
        int lx = card.x + card.width - S(20) - totalW;
        cv.Text(less, lx, legendY, lf, Col(t.text_secondary));
        lx += cv.Measure(less, lf).x + S(8);
        static const int kLegendMix[5] = { 0, 20, 45, 72, 100 };
        for (int k = 0; k < 5; ++k) {
            const ColorRGBA8 c = k == 0 ? base : mix8(base, t.accent, kLegendMix[k]);
            cv.Round(wxRect(lx + k * (sw + sgap), legendY + S(2), sw, sw), S(2), Col(c));
        }
        lx += 5 * sw + 4 * sgap + S(8);
        cv.Text(more, lx, legendY, lf, Col(t.text_secondary));

        if (maxUs <= 0) {
            const wxString msg = U8(Tr("stats.chart.empty_generic", "暂无阅读记录"));
            const wxSize m = cv.Measure(msg, lf);
            cv.Text(msg, card.x + (card.width - m.x) / 2, gy + (gridH - m.y) / 2, lf,
                    Col(t.text_secondary));
        }
    }

    void DrawHours(uikit::Canvas& cv, const wxRect& card, const theme::ThemeTokens& t)
    {
        DrawCard(cv, card, t);
        const wxFont lf = uikit::Font(9);
        int64_t maxUs = 0;
        for (int h = 0; h < 24; ++h) maxUs = std::max(maxUs, data_.hourUs[static_cast<std::size_t>(h)]);
        if (maxUs <= 0) {
            const wxString msg = U8(Tr("stats.chart.empty_generic", "暂无阅读记录"));
            const wxSize m = cv.Measure(msg, lf);
            cv.Text(msg, card.x + (card.width - m.x) / 2, card.y + (card.height - m.y) / 2, lf,
                    Col(t.text_secondary));
            return;
        }
        const int padX = S(20);
        const int plotX = card.x + padX;
        const int plotW = card.width - padX * 2;
        const int baseline = card.y + card.height - S(26);
        const int plotH = std::max(S(20), baseline - card.y - S(14));
        const int slot = std::max(1, plotW / 24);
        const int bw = std::max(S(3), std::min(S(16), slot - S(5)));
        cv.Line(plotX, baseline, plotX + plotW, baseline, Col(t.border), 1.0);
        for (int h = 0; h < 24; ++h) {
            const int64_t us = data_.hourUs[static_cast<std::size_t>(h)];
            int bh = maxUs > 0 ? static_cast<int>(std::lround(static_cast<double>(us) / maxUs * plotH)) : 0;
            if (us > 0 && bh < S(2)) bh = S(2);
            const int cx = plotX + slot * h + slot / 2;
            if (bh > 0) DrawBar(cv, cx, baseline, bw, bh, Col(t.accent));
            else cv.Round(wxRect(cx - std::max(1, bw / 2), baseline - S(2), std::max(1, bw), S(2)),
                          S(1), Col(t.track_bg));
            if (h % 6 == 0) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "%02d", h);
                const wxString lab = wxString::FromUTF8(buf);
                const int lw = cv.Measure(lab, lf).x;
                cv.Text(lab, cx - lw / 2, baseline + S(7), lf, Col(t.text_secondary));
            }
        }
    }

    void DrawRhythm(uikit::Canvas& cv, const theme::ThemeTokens& t)
    {
        const int x = ContentX();
        const int w = ContentW();
        int y = HeaderH() + S(8) - scroll_;
        DrawSectionTitle(cv, x, y, Tr("stats.heat.title", "阅读日历（近 120 天）"), t);
        y += SecTitleH();
        DrawHeatmap(cv, wxRect(x, y, w, HeatH()), t);
        y += HeatH() + S(22);
        DrawSectionTitle(cv, x, y, Tr("stats.hour.title", "24 小时时段分布"), t);
        y += SecTitleH();
        DrawHours(cv, wxRect(x, y, w, HourH()), t);
    }

    // ---------------- 滚动条 ----------------
    bool ScrollbarVisible() const { return MaxScroll() > 0; }
    wxRect TrackRect() const
    {
        const wxSize sz = GetClientSize();
        const int top = ContentTop() + S(8);
        const int bottom = sz.y - S(10);
        return wxRect(sz.x - S(13), top, S(6), std::max(0, bottom - top));
    }
    wxRect ThumbRect() const
    {
        const wxRect tr = TrackRect();
        if (!ScrollbarVisible() || tr.height <= 0) return wxRect();
        const int ms = MaxScroll();
        const int thumbH = std::min(tr.height,
            std::max(S(32), static_cast<int>(std::lround(tr.height * static_cast<double>(ViewH()) /
                                                         std::max(1, contentH_)))));
        const int travel = std::max(0, tr.height - thumbH);
        const int ty = tr.y + (ms > 0 ? static_cast<int>(std::lround(static_cast<double>(scroll_) / ms * travel)) : 0);
        return wxRect(tr.x, ty, tr.width, thumbH);
    }
    void DrawScrollbar(uikit::Canvas& cv, const theme::ThemeTokens& t)
    {
        if (!ScrollbarVisible()) return;
        const wxRect tr = TrackRect();
        const wxRect th = ThumbRect();
        cv.Round(tr, S(3), Col(t.track_bg));
        cv.Round(th, S(3), (dragThumb_ || hoverScrollbar_) ? Col(t.accent) : Col(t.border));
    }

    // ---------------- 命中检测 ----------------
    int ButtonAt(const wxPoint& p) const
    {
        if (btnBack_.Contains(p)) return BtnBack;
        if (btnCsv_.Contains(p)) return BtnCsv;
        if (btnMd_.Contains(p)) return BtnMd;
        return BtnNone;
    }

    int NavAt(const wxPoint& p) const
    {
        for (int i = 0; i < kNavCount; ++i)
            if (navRects_[i].Contains(p)) return i;
        return -1;
    }

    int SortColAt(const wxPoint& p) const
    {
        if (p.y < HeaderH() || p.y >= ContentTop()) return -1;
        const BookCols bc = page_ == kBooks ? bookCols_ : BookCols();
        if (page_ == kBooks) {
            if (p.x >= bc.titleX && p.x < bc.titleX + bc.titleW) return ColTitle;
            for (int i = 2; i <= 6; ++i)
                if (bc.c[i].shown && p.x >= bc.c[i].x && p.x < bc.c[i].x + bc.c[i].w) return i;
            return -1;
        }
        if (page_ == kChapters) {
            const ChCols& cc = chCols_;
            if (p.x >= cc.c[0].x && p.x < cc.c[0].x + cc.c[0].w) return 0;
            for (int i = 1; i <= 3; ++i)
                if (cc.c[i].shown && p.x >= cc.c[i].x && p.x < cc.c[i].x + cc.c[i].w) return i;
        }
        return -1;
    }

    int RowAt(const wxPoint& p) const
    {
        if (p.y < ContentTop() || p.y >= GetClientSize().y) return -1;
        if (p.x < ContentX() || p.x >= ContentX() + ContentW()) return -1;
        if (page_ == kBooks) {
            const int idx = (p.y - ContentTop() + scroll_ - S(4)) / BookRowH();
            if (idx >= 0 && idx < static_cast<int>(order_.size())) return idx;
        } else if (page_ == kChapters) {
            const int idx = (p.y - ContentTop() + scroll_ - S(4)) / ChapterRowH();
            if (idx >= 0 && idx < static_cast<int>(chapterOrder_.size())) return idx;
        }
        return -1;
    }

    void SetHand(bool on)
    {
        if (hand_ == on) return;
        hand_ = on;
        static wxCursor arrow(wxCURSOR_ARROW);
        static wxCursor hand(wxCURSOR_HAND);
        SetCursor(on ? hand : arrow);
    }

    void UpdateHover(const wxPoint& p)
    {
        int nav = -1, btn = BtnNone, sortCol = -1, row = -1, chRow = -1;
        bool sb = false;
        const wxSize sz = GetClientSize();
        const bool inSb = ScrollbarVisible() && p.x >= sz.x - S(18) && p.y >= ContentTop();
        if (inSb) {
            sb = true;
        } else {
            nav = NavAt(p);
            if (nav < 0) {
                btn = ButtonAt(p);
                if (btn == BtnNone) {
                    sortCol = SortColAt(p);
                    if (sortCol < 0) {
                        const int r = RowAt(p);
                        if (page_ == kBooks) row = r;
                        else if (page_ == kChapters) chRow = r;
                    }
                }
            }
        }
        const bool changed = nav != hoverNav_ || btn != hoverBtn_ || sortCol != hoverSortCol_ ||
                             row != hoverRow_ || chRow != hoverChRow_ || sb != hoverScrollbar_;
        hoverNav_ = nav;
        hoverBtn_ = btn;
        hoverSortCol_ = sortCol;
        hoverRow_ = row;
        hoverChRow_ = chRow;
        hoverScrollbar_ = sb;
        SetHand(nav >= 0 || btn != BtnNone || sortCol >= 0 || row >= 0 || sb);
        if (changed) Refresh(false);
    }

    // ---------------- 事件 ----------------
    void OnPaint(wxPaintEvent&)
    {
        wxAutoBufferedPaintDC dc(this);
        RenderTo(dc);
    }

    void OnSize(wxSizeEvent& e)
    {
        hoverNav_ = hoverBtn_ = hoverSortCol_ = hoverRow_ = hoverChRow_ = -1;
        hoverScrollbar_ = false;
        RecalcLayout();
        // 先重算新尺寸下的上限再夹取，否则 resize 会把阅读统计滚回顶部。
        scroll_ = std::clamp(scroll_, 0, MaxScroll());
        Refresh(false);
        e.Skip();
    }

    void OnMotion(wxMouseEvent& e)
    {
        const wxPoint p = e.GetPosition();
        if (dragThumb_) {
            const wxRect tr = TrackRect();
            const int thH = ThumbRect().height;
            const int travel = std::max(0, tr.height - thH);
            if (travel > 0) {
                const int ny = std::clamp(p.y - dragGrabDy_ - tr.y, 0, travel);
                const int ns = static_cast<int>(std::lround(static_cast<double>(ny) / travel * MaxScroll()));
                if (ns != scroll_) {
                    scroll_ = std::clamp(ns, 0, MaxScroll());
                    hoverRow_ = -1;
                    hoverChRow_ = -1;
                    Refresh(false);
                }
            }
            return;
        }
        UpdateHover(p);
    }

    void OnLeave(wxMouseEvent&)
    {
        if (!dragThumb_ && (hoverNav_ >= 0 || hoverBtn_ != BtnNone || hoverSortCol_ >= 0 ||
                            hoverRow_ >= 0 || hoverChRow_ >= 0 || hoverScrollbar_)) {
            hoverNav_ = hoverBtn_ = hoverSortCol_ = hoverRow_ = hoverChRow_ = -1;
            hoverScrollbar_ = false;
            SetHand(false);
            Refresh(false);
        }
    }

    void OnLeftDown(wxMouseEvent& e)
    {
        SetFocus();
        const wxPoint p = e.GetPosition();
        if (ScrollbarVisible()) {
            const wxSize sz = GetClientSize();
            if (p.x >= sz.x - S(18) && p.y >= ContentTop()) {
                const wxRect tr = TrackRect();
                wxRect th = ThumbRect();
                if (!th.Contains(p)) {
                    const int travel = std::max(0, tr.height - th.height);
                    if (travel > 0) {
                        const int ty = std::clamp(p.y - th.height / 2, tr.y, tr.y + travel);
                        const int ns = static_cast<int>(std::lround(
                            static_cast<double>(ty - tr.y) / travel * MaxScroll()));
                        scroll_ = std::clamp(ns, 0, MaxScroll());
                        th = ThumbRect();
                        Refresh(false);
                    }
                }
                dragThumb_ = true;
                dragGrabDy_ = p.y - th.y;
                if (!HasCapture()) CaptureMouse();
                Refresh(false);
                return;
            }
        }
        e.Skip();
    }

    void EndDrag()
    {
        if (!dragThumb_) return;
        dragThumb_ = false;
        if (HasCapture()) ReleaseMouse();
        Refresh(false);
    }

    void OnLeftUp(wxMouseEvent& e)
    {
        if (dragThumb_) { EndDrag(); return; }
        const wxPoint p = e.GetPosition();
        const int btn = ButtonAt(p);
        if (btn == BtnCsv || btn == BtnMd) {
            const bool csv = btn == BtnCsv;
            // 导出前重读统计库：聚合同样走线程，弹模态文件框留到 UI 线程。
            auto alive = alive_;
            std::thread([this, csv, alive]() {
                ui_portable::StatsData fresh;
                ui_portable::stats_load(fresh);
                if (!alive->load() || !wxTheApp) return;
                wxTheApp->CallAfter([csv, data = std::move(fresh)]() mutable {
                    if (csv) ui_portable::export_stats_csv(data);
                    else ui_portable::export_stats_markdown(data);
                });
            }).detach();
            return;
        }
        if (btn == BtnBack) { SetPage(kBooks); return; }
        const int nav = NavAt(p);
        if (nav >= 0) { SetPage(kNavOrder[nav]); return; }
        const int sc = SortColAt(p);
        if (sc >= 0) {
            if (page_ == kBooks) SortBooksBy(sc);
            else SortChaptersBy(sc);
            return;
        }
        if (page_ == kBooks) {
            const int r = RowAt(p);
            if (r >= 0 && r < static_cast<int>(order_.size())) SelectBook(order_[static_cast<std::size_t>(r)], true);
        }
        e.Skip();
    }

    void OnWheel(wxMouseEvent& e)
    {
        if (!ScrollbarVisible()) return;
        const int delta = e.GetWheelDelta() != 0 ? e.GetWheelDelta() : 120;
        const int rot = e.GetWheelRotation();
        int dy = -static_cast<int>(std::lround(static_cast<double>(rot) / delta * S(72)));
        if (dy == 0 && rot != 0) dy = rot > 0 ? -S(24) : S(24);
        ScrollTo(scroll_ + dy);
        const wxPoint pt = ScreenToClient(wxGetMousePosition());
        UpdateHover(pt);
    }

    void OnCaptureLost(wxMouseCaptureLostEvent&)
    {
        dragThumb_ = false;
        Refresh(false);
    }

    void OnKey(wxKeyEvent& e)
    {
        const int code = e.GetKeyCode();
        switch (code) {
        case WXK_ESCAPE:
            if (dragThumb_) { EndDrag(); return; }
            if (page_ == kChapters) { SetPage(kBooks); return; }
            if (wxTopLevelWindow* tlw = wxDynamicCast(wxGetTopLevelParent(this), wxTopLevelWindow)) tlw->Close();
            return;
        case WXK_BACK:
            if (page_ == kChapters) { SetPage(kBooks); return; }
            break;
        case WXK_PAGEUP:
            ScrollTo(scroll_ - std::max(S(40), ViewH() - S(48)));
            return;
        case WXK_PAGEDOWN:
            ScrollTo(scroll_ + std::max(S(40), ViewH() - S(48)));
            return;
        case WXK_HOME:
            ScrollTo(0);
            return;
        case WXK_END:
            ScrollTo(MaxScroll());
            return;
        case WXK_UP:
            ScrollTo(scroll_ - S(48));
            return;
        case WXK_DOWN:
            ScrollTo(scroll_ + S(48));
            return;
        case WXK_RETURN:
            if (page_ == kBooks && hoverRow_ >= 0 && hoverRow_ < static_cast<int>(order_.size())) {
                SelectBook(order_[static_cast<std::size_t>(hoverRow_)], true);
                return;
            }
            break;
        case WXK_TAB:
            if (e.ControlDown()) {
                int idx = NavIndexForPage(page_);
                SetFocus();
                SetPage(kNavOrder[(idx + 1) % kNavCount]);
                return;
            }
            break;
        default: break;
        }
        e.Skip();
    }

private:
    ui_portable::StatsData data_;
    std::vector<int> order_;
    std::vector<chapter_stats::ChapterDuration> chapters_;
    std::vector<int> chapterOrder_;
    std::string selectedPath_;
    std::string loadedPath_;
    int64_t maxChapterSec_ = 0;

    int page_ = kOverview;
    int sortCol_ = ColDur;
    bool sortDesc_ = true;
    int chSortCol_ = 1;
    bool chSortDesc_ = true;
    int selectedBook_ = -1;

    int contentH_ = 0;
    int scroll_ = 0;
    bool dumpMode_ = false;

    wxRect navRects_[kNavCount];
    wxRect btnBack_;
    wxRect btnCsv_;
    wxRect btnMd_;
    BookCols bookCols_;
    ChCols chCols_;

    int hoverNav_ = -1;
    int hoverBtn_ = BtnNone;
    int hoverSortCol_ = -1;
    int hoverRow_ = -1;
    int hoverChRow_ = -1;
    bool hoverScrollbar_ = false;
    bool hand_ = false;

    bool dragThumb_ = false;
    int dragGrabDy_ = 0;

    // 异步装载（SIMP-18 S1）：alive_ 供工作线程判断面板是否还在。
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
    bool loading_ = false;
    bool forceSync_ = false;
    LoadGate loadGate_;      // 全量数据装载
    LoadGate chapterGate_;   // 章节列表装载
};

wxFrame* g_win = nullptr;
StatsPanel* g_panel = nullptr;
int g_theme_sub = 0;

void unsubscribe_theme()
{
    if (g_theme_sub) { theme_mgr::unsubscribe(g_theme_sub); g_theme_sub = 0; }
}

void do_close()
{
    if (!g_win) return;
    unsubscribe_theme();
    wxFrame* w = g_win;
    g_win = nullptr;
    g_panel = nullptr;
    w->Destroy();
}

} // namespace

void open(int page)
{
    page = StatsPanel::NormalizePage(page);
    if (g_win) {
        if (g_panel) {
            g_panel->ReloadData();
            g_panel->SetPage(page);
        }
        g_win->Raise();
        g_win->Show();
        if (g_panel) g_panel->SetFocus();
        return;
    }

    wxWindow* parent = wxTheApp ? wxTheApp->GetTopWindow() : nullptr;
    const std::string title = Tr("stats.title", "阅读统计");
    g_win = new wxFrame(parent, wxID_ANY, U8(title), wxDefaultPosition,
                        wxDefaultSize, wxDEFAULT_FRAME_STYLE);
    uikit::ApplyAppIcon(g_win);
    g_win->SetSize(g_win->FromDIP(wxSize(1000, 740)));
    g_win->SetMinSize(g_win->FromDIP(wxSize(760, 560)));
    g_panel = new StatsPanel(g_win, page);
    auto* sizer = new wxBoxSizer(wxVERTICAL);
    sizer->Add(g_panel, 1, wxEXPAND);
    g_win->SetSizer(sizer);
    g_win->Layout();

    g_theme_sub = theme_mgr::subscribe([] {
        if (g_panel) g_panel->ReloadTheme();
    });
    g_win->Bind(wxEVT_CLOSE_WINDOW, [](wxCloseEvent& e) {
        unsubscribe_theme();
        g_panel = nullptr;
        g_win = nullptr;
        e.Skip();
    });
    g_win->Bind(wxEVT_ACTIVATE, [](wxActivateEvent& e) {
        if (e.GetActive() && g_panel) g_panel->ReloadData();
        e.Skip();
    });
    g_win->Centre();
    g_win->Show();
    g_panel->SetFocus();
}

void close() { do_close(); }

bool is_open() { return g_win != nullptr; }

bool render_page_png(const std::string& path_utf8, int scroll_y, int page,
                     int book_index, int sort_col, int sort_desc)
{
    const wxSize sz(1000, 740);
    wxFrame frame(nullptr, wxID_ANY, wxT("dump"), wxDefaultPosition, sz);
    frame.Hide();
    StatsPanel panel(&frame, page);
    panel.EnableSyncLoad();
    panel.SetSize(sz);
    if (sort_col >= 0) panel.SetSortForTest(sort_col, sort_desc != 0);
    if (book_index >= 0) panel.OpenBookForTest(book_index);

    // 位图按设备像素分配 + DC 同倍率绘制（同 SettingsWindow::render_page_png 的口径）。
    // 24 位：GDI 文本绘制不写 alpha，32 位位图存 PNG 后文字会被透明通道吞掉。
    const double scale = plat::ui_scale_factor();
    wxBitmap bmp(static_cast<int>(std::ceil(sz.x * scale)),
                 static_cast<int>(std::ceil(sz.y * scale)), 24);
    {
        wxMemoryDC mdc(bmp);
        mdc.SetContentScale(scale);
        panel.RenderForDump(mdc, scroll_y);
    }
    wxImage img = bmp.ConvertToImage();
    return img.IsOk() && img.SaveFile(U8(path_utf8), wxBITMAP_TYPE_PNG);
}

} // namespace stats_win
