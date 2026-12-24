// StatsWindow.cpp —— 阅读统计：全自绘界面（wxDC + UiKit，零 HTML / litehtml）。
//
// 左侧固定导航（概览 / 书目 / 章节 / 阅读节律）+ 右侧标题与内容区。
// 书目与章节列表按固定行高虚拟化绘制（仅画可见行），滚轮/键盘/自绘滚动条拖拽，
// 表头点击排序；点击书目下钻到该书目的章节时长页。
#include "StatsWindow.h"

#include <cwctype>

#include "HostInternal.h"
#include "RepaintThrottle.h"    // 悬停重绘合并（<=1 次 / 16 ms）
#include "ScrollBarPaint.h"     // spec §16：与阅读视图共用的滚动条几何/绘制/命中
#include "StatsLoadGate.h"
#include "StatNumberFormat.h"   // 数字四段排版（§7.2）
#include "Draw.h"
#include "ThemeManager.h"
#include "WxPortableHost.h"
#include "../Book/ChapterStats.h"
#include "../Core/Lang.h"
#include "../Core/Theme.h"
#include "../Platform/Platform.h"   // plat::ui_scale_factor：离屏导出按设备像素分配位图


#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <ctime>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <memory>
#include <numeric>
#include <string>
#include <thread>
#include <vector>
#include "DesignMetrics.h"

namespace stats_win {

namespace {

using draw::U8;
using draw::Col;

// 版式：恢复原来的四页导航（概览 / 书目 / 章节 / 阅读节律）。范围切换（近 7 天 /
// 近 30 天 / 全部）不再占左栏主导航，改为标题行右侧一行小控件（见 DrawHeader）。
// 2026-12-22 用户判：「原来的那几个分页都不在了」「现在的设计太大了」——旧页一页都不许消失。
enum PageId { kOverview = 0, kBooks = 1, kChapters = 2, kRhythm = 3 };
enum RangeId { kRange7 = 0, kRange30 = 1, kRangeAll = 2 };
enum BookColId { ColRank = 0, ColTitle = 1, ColPct = 2, ColDur = 3, ColOpens = 4, ColAvg = 5, ColLast = 6 };
enum BtnId { BtnNone = 0, BtnCsv = 1, BtnMd = 2, BtnBack = 3, BtnRange7 = 4, BtnRange30 = 5, BtnRangeAll = 6, BtnEmpty = 7 };

// 空态主操作：同一个按钮三种去向（打开文件 / 切到全部 / 回书目）。
enum EmptyAction { EmptyNone = 0, EmptyOpenFile = 1, EmptyAllRange = 2, EmptyGoBooks = 3 };

constexpr int kNavCount = 4;
constexpr int kNavOrder[kNavCount] = { kOverview, kBooks, kChapters, kRhythm };
const char* const kNavKeys[kNavCount] = {
    "stats.nav.overview", "stats.nav.books", "stats.nav.chapters", "stats.nav.rhythm" };
const char* const kNavDefs[kNavCount] = { "概览", "书目", "章节", "阅读节律" };

// 范围 → 天数（0 = 全部）。
int days_for_range(int range)
{
    if (range == kRange7) return 7;
    if (range == kRange30) return 30;
    return 0;
}

// 天数 → 范围（章节页返回时用）。
int range_for_days(int days)
{
    if (days == 7) return kRange7;
    if (days == 30) return kRange30;
    return kRangeAll;
}

std::string Tr(const char* key, const char* fallback)
{
    return std::string(lang::tr_or(key, fallback));
}

// 反臂开关（只用于取证）：SR_STATS_BUGS_OLD=1 把本批修好的六处行为还原成旧版，
// 同一二进制里跑「关闸＝旧缺陷复现 / 开闸＝不复发」两臂。默认关，正式行为不变。
bool stats_bug_old()
{
    static const bool old = [] {
        const char* v = std::getenv("SR_STATS_BUGS_OLD");
        return v != nullptr && *v != '\0' && *v != '0';
    }();
    return old;
}

// 图表灰阶：非交互图形只用「背景 ↔ 正文色」的灰阶混合表达量级（越满越深），
// 不带色相。强调色留给可点元素与当前选中态——否则读者分不清「什么能点」。
widgets::Color ChartInk(const theme::ThemeTokens& t, double strength)
{
    const int pct = std::clamp(static_cast<int>(std::lround(strength * 100.0)), 18, 100);
    return draw::Mix(t.window_bg, t.text_primary, pct);
}

// 图表 4 档灰阶（design-spec §6）：把「背景 ↔ 正文色」按固定比例混合成四档，
// 不再按量级连续取值。四档比例取规范 Paper 四色相对 bg / ink 的墨量
// （13% / 32% / 48% / 63%）——三套主题共用同一组比例，Paper 复现规范值，
// Sepia / Ink 自动同调，不新增按控件命名的 token。
widgets::Color ChartStep(const theme::ThemeTokens& t, int step)
{
    static const int kPct[4] = { 13, 32, 48, 63 };
    return draw::Mix(t.window_bg, t.text_primary, kPct[std::clamp(step, 0, 3)]);
}

// 数值 → 4 档下标（0 最浅）。0 值单独走 track_bg，不进这四档。
int ChartStepOf(int64_t v, int64_t max)
{
    if (v <= 0 || max <= 0) return -1;
    const double k = static_cast<double>(v) / static_cast<double>(max);
    if (k <= 0.25) return 0;
    if (k <= 0.5) return 1;
    if (k <= 0.75) return 2;
    return 3;
}

// 忽略大小写的宽串比较（原 wxString::CmpNoCase）。
int cmp_no_case(const std::wstring& a, const std::wstring& b)
{
    std::wstring la = a, lb = b;
    for (auto& ch : la) ch = static_cast<wchar_t>(std::towlower(ch));
    for (auto& ch : lb) ch = static_cast<wchar_t>(std::towlower(ch));
    return la < lb ? -1 : (la > lb ? 1 : 0);
}

struct ColGeom {
    bool shown = false;
    int x = 0;
    union { int w = 0; int width; };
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

class StatsPanel : public widgets::Widget {
public:
    StatsPanel(widgets::Widget* parent, int page)
        : widgets::Widget(parent, widgets::Rect(0, 0, 10, 10),
                          widgets::kBorderNone | widgets::kWantChars)
        , pageId_(NormalizePage(page))
    {
        repaintTimer_ = new widgets::Timer(this, 0);
        repaintTimer_->on_tick = [this](int) { OnRepaintTimer(); };
        days_ = days_for_range(range_);
        ReloadData();
    }

    void on_paint(widgets::Canvas& dc) override { RenderTo(dc); }

    bool on_event(const SDL_Event& e) override
    {
        switch (e.type) {
        case SDL_EVENT_WINDOW_RESIZED:
            OnSize();
            return false;
        case SDL_EVENT_MOUSE_MOTION:
            OnMotion(widgets::Point(static_cast<int>(e.motion.x) - rect().x,
                                    static_cast<int>(e.motion.y) - rect().y));
            return false;
        case SDL_EVENT_WINDOW_MOUSE_LEAVE:
            OnLeave();
            return false;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            if (e.button.button == SDL_BUTTON_LEFT) {
                OnLeftDown(widgets::Point(static_cast<int>(e.button.x) - rect().x,
                                          static_cast<int>(e.button.y) - rect().y));
                return true;
            }
            return false;
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (e.button.button == SDL_BUTTON_LEFT) {
                OnLeftUp(widgets::Point(static_cast<int>(e.button.x) - rect().x,
                                        static_cast<int>(e.button.y) - rect().y));
                return true;
            }
            return false;
        case SDL_EVENT_MOUSE_WHEEL:
            OnWheel(e.wheel.y);
            return true;
        case SDL_EVENT_KEY_DOWN:
            OnKey(e);
            return true;
        default:
            return false;
        }
    }

    static int NormalizePage(int p) { return std::clamp(p, 0, 3); }

    ~StatsPanel() override
    {
        alive_->store(false);
        if (repaintTimer_) {
            repaintTimer_->stop();
            delete repaintTimer_;
            repaintTimer_ = nullptr;
        }
    }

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
        // 上一次装配立刻标停：读库途中的扫描真的停下，不是读完再丢。
        if (cancel_) cancel_->store(true);
        auto token = std::make_shared<std::atomic<bool>>(false);
        cancel_ = token;
        loading_ = true;
        invalidate();
        auto alive = alive_;
        const int days = days_;
        std::thread([this, gen, alive, days, token]() {
            StatsPage fresh;
            stats_page::build(ui_portable::stats_data_dir(), days, token.get(), fresh,
                               stats_page::load_book_words);
            if (fresh.cancelled) return;   // 已被新代次取代：丢弃，不回报
            if (!alive->load()) return;
            widgets::App::instance().post([this, gen, alive, loaded = std::move(fresh)]() mutable {
                if (!alive->load() || !loadGate_.accept(gen)) return;
                ApplyLoaded(std::move(loaded));
            });
        }).detach();
    }

    void LoadNow()
    {
        StatsPage fresh;
        stats_page::build(ui_portable::stats_data_dir(), days_, nullptr, fresh,
                          stats_page::load_book_words);
        ApplyLoaded(std::move(fresh));
    }

    void ApplyLoaded(StatsPage loaded)
    {
        const std::string keep = selectedPath_;
        loading_ = false;
        stats_ = std::move(loaded);
        BuildTitleMap();
        BuildBookOrder();
        selectedBook_ = -1;
        if (!keep.empty()) {
            for (std::size_t i = 0; i < stats_.meta.books.size(); ++i) {
                if (stats_.meta.books[i].path == keep) { selectedBook_ = static_cast<int>(i); break; }
            }
        }
        if (selectedBook_ >= 0) {
            selectedPath_ = stats_.meta.books[static_cast<std::size_t>(selectedBook_)].path;
            if (ChaptersStale()) LoadChapters();
        } else if (pageId_ != kChapters) {
            if (!keep.empty()) { selectedPath_.clear(); loadedPath_.clear(); chapters_.clear(); chapterOrder_.clear(); }
        }
        if (pageId_ == kChapters) EnsureSelectedBook();
        RecalcLayout();
        invalidate();
    }

    // 范围切换（右上角芯片）：页面不动、只换数据窗口。
    // 三页（概览 / 书目 / 节律）的全部数值都由它决定，所以这一处必须是活的。
    void SetRange(int range)
    {
        range = std::clamp(range, 0, 2);
        if (range == range_) return;
        range_ = range;
        const int nextDays = days_for_range(range_);
        if (nextDays == days_) { invalidate(); return; }
        days_ = nextDays;
        // 章节列表是按范围聚合出来的，换范围必须重取（不能留着旧范围的章时长）。
        loadedPath_.clear();
        chapters_.clear();
        chapterOrder_.clear();
        cursorChRow_ = -1;
        cursorBookRow_ = -1;
        scroll_ = 0;
        RecalcLayout();
        ReloadData();
    }

    // 每页视图快照（D7）：返回来源页时恢复滚动 / 排序 / 选中行；选中用稳定键
    // （书 = books.book_key，章 = spineId）而不是行号，排序变了也不会跳行。
    struct PageView {
        int scroll = 0;
        int sortCol = -1;
        bool sortDesc = true;
        std::string cursorKey;
        std::string owner;   // 章节页：这份快照属于哪本书
        int focusIdx = -1;
        bool valid = false;
    };

    void SavePageView(int page)
    {
        if (page < 0 || page > kRhythm) return;
        PageView& v = views_[page];
        v.valid = true;
        v.scroll = scroll_;
        v.focusIdx = focusIdx_;
        if (page == kBooks) {
            v.sortCol = sortCol_;
            v.sortDesc = sortDesc_;
            v.cursorKey = BookKeyAtRow(cursorBookRow_);
        } else if (page == kChapters) {
            v.sortCol = chSortCol_;
            v.sortDesc = chSortDesc_;
            const int spine = ChapterSpineAtRow(cursorChRow_);
            v.cursorKey = spine >= 0 ? std::to_string(spine) : std::string();
            v.owner = selectedPath_;
        }
    }

    void RestorePageView(int page)
    {
        if (page < 0 || page > kRhythm) return;
        const PageView& v = views_[page];
        if (!v.valid) {
            scroll_ = 0;
            return;
        }
        if (page == kBooks) {
            if (v.sortCol >= 0) {
                sortCol_ = v.sortCol;
                sortDesc_ = v.sortDesc;
                BuildBookOrder();
            }
            scroll_ = v.scroll;
            cursorBookRow_ = -1;
            if (!v.cursorKey.empty()) {
                for (int i = 0; i < static_cast<int>(order_.size()); ++i) {
                    if (BookKeyAtRow(i) == v.cursorKey) { cursorBookRow_ = i; break; }
                }
            }
            if (v.focusIdx >= 0) focusIdx_ = v.focusIdx;
        } else if (page == kChapters) {
            if (v.sortCol >= 0) {
                chSortCol_ = v.sortCol;
                chSortDesc_ = v.sortDesc;
                BuildChapterOrder();
            }
            if (v.owner == selectedPath_) {
                scroll_ = v.scroll;
                if (!v.cursorKey.empty()) {
                    const int spine = std::atoi(v.cursorKey.c_str());
                    for (int i = 0; i < static_cast<int>(chapterOrder_.size()); ++i) {
                        if (ChapterSpineAtRow(i) == spine) { cursorChRow_ = i; break; }
                    }
                }
            }
        } else {
            scroll_ = v.scroll;
        }
    }

    // D7：返回 = 回「来处」（从书目进章节就回书目，从概览直进就回概览），
    // 并恢复该页自己的滚动 / 排序 / 选中行。「‹书目」按钮与面包屑同走这一条。
    void GoBackToSource()
    {
        int target = prevPage_;
        if (target == kChapters || target < 0 || target > kRhythm) target = kOverview;
        SetPage(target);
    }

    void SetPage(int page)
    {
        page = NormalizePage(page);
        const int from = pageId_;
        if (from != page) SavePageView(from);
        if (page == kChapters) EnsureSelectedBook();
        // 页面切换不改范围：范围由右上角控件单独驱动（见 SetRange）。
        pageId_ = page;
        if (from != page) prevPage_ = from;
        // 换页后焦点位可能落到新页站数之外（例如从旧的 442 行口径过来）。
        if (focusIdx_ >= focus_count()) focusIdx_ = focus_count() - 1;
        scroll_ = 0;
        cursorChRow_ = -1;
        cursorBookRow_ = -1;
        dragThumb_ = false;
        hoverNav_ = hoverBtn_ = hoverSortCol_ = hoverRow_ = hoverChRow_ = -1;
        hoverScrollbar_ = false;
        RecalcLayout();
        RestorePageView(pageId_);
        RecalcLayout();   // 恢复的 scroll 按新页的 contentH_ 夹一次
        invalidate();
    }

    void ReloadTheme() { invalidate(); }

    void SetSortForTest(int col, bool desc)
    {
        if (col < ColTitle || col > ColLast) return;
        sortCol_ = col;
        sortDesc_ = desc;
        BuildBookOrder();
        RecalcLayout();
    }

    // 出图钩子：注入「当前打开的书」（真实运行时来自宿主 active book）。
    void SetCurrentBookForTest(const std::string& path) { testBookPath_ = path; }

    // 出图钩子：把行光标放到第 r 行（章节页），用于给「选中底」出图。
    void SetCursorRowForTest(int r) { cursorChRow_ = r; cursorBookRow_ = r; }

    void OpenBookForTest(int orderIndex)
    {
        const int meta = RowMetaIndex(orderIndex);
        if (meta >= 0) SelectBook(meta, true);
    }

    // 钩子自测：连续切范围（走异步装配），停一会儿后回读「停在哪档 + 显示的是不是那档」。
    std::string RunSwitchTest(const std::vector<int>& pages, int settle_ms)
    {
        auto pump = [](int ms) {
            const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
            do {
                widgets::App::instance().yield();   // 让 CallAfter 回投与定时器真的跑起来
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            } while (std::chrono::steady_clock::now() < until);
        };
        for (int p : pages) {
            SetPage(p);
            pump(20);
        }
        pump(settle_ms);
        StatsPage ref;
        stats_page::build(ui_portable::stats_data_dir(), days_, nullptr, ref);
        const std::string log =
            std::string("pages=") + [&pages] {
                std::string j;
                for (int p : pages) { if (!j.empty()) j += ","; j += std::to_string(p); }
                return j;
            }() +
            " final_page=" + std::to_string(pageId_) + " days=" + std::to_string(days_) +
            " shown_us=" + std::to_string(stats_.summary.total_us) +
            " expected_us=" + std::to_string(ref.summary.total_us) +
            " loading=" + (loading_ ? "1" : "0") + "\n";
        return log;
    }

    // 钩子自测：焦点环（Tab 序列 + Enter 激活）与 hover 命中（日历格 / 时段柱）。
    // 先真画一遍拿到命中区，再驱动与真实事件同一份逻辑（HandleKey / UpdateHover）。
    // 钩子自测：本批五处缺陷的判据。每个数字都能失败（旧行为见报告的反臂）。
    // 离屏渲染一帧到 RGB24 缓冲（自测读像素用）。
    std::vector<unsigned char> dump_rgb(int scroll_y, int w = 1000, int h = 740)
    {
        std::vector<unsigned char> out(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 3, 0);
        SDL_Surface* surf = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_RGBA32);
        if (!surf) return out;
        widgets::Canvas mc(surf, 1.0);
        RenderForDump(mc, scroll_y);
        mc.present(surf);
        SDL_ConvertPixels(w, h, surf->format, surf->pixels, surf->pitch,
                          SDL_PIXELFORMAT_RGB24, out.data(), w * 3);
        SDL_DestroySurface(surf);
        return out;
    }

    std::string RunBugTest()
    {
        std::string log;
        auto render = [&](int scroll_y) {
            SDL_Surface* surf = SDL_CreateSurface(1000, 740, SDL_PIXELFORMAT_RGBA32);
            if (!surf) return;
            widgets::Canvas mc(surf, 1.0);
            RenderForDump(mc, scroll_y);
            SDL_DestroySurface(surf);
        };

        // ---- 缺陷 1：命中表按帧重建（120 帧后必须仍等于可见行数）----
        SetPage(kBooks);
        for (int i = 0; i < 120; ++i) render(0);
        int visibleRows = 0;
        for (int i = 0; i < PerBookRows(); ++i) {
            const int t = BookRowTop(i);
            if (t + BookRowH() > ContentTop() && t < ContentTop() + ViewH()) ++visibleRows;
        }
        log += "books=" + std::to_string(stats_.perBook.books.size()) +
               " bookrows_size=" + std::to_string(bookRows_.size()) +
               " bookrows_expected=" + std::to_string(visibleRows) + " ";
        // 滚动后命中的必须是「这一帧画在指针下的那一行」：短窗口下书目页才滚得动。
        set_size(1000, 560);
        render(0);
        const int maxScroll = MaxScroll();
        render(BookRowH() * 2);
        const widgets::Point rowPt(ContentX() + S(8), BookRowTop(0) + BookRowH() / 2);
        const int hitRow = RowAt(rowPt);
        log += "bookrows_maxscroll=" + std::to_string(maxScroll) +
               " rowhit=" + std::to_string(hitRow) + " rowhit_expected=0 ";
        set_size(1000, 740);

        // ---- 缺陷 6：438 本也滚得到底（虚拟化 + 滚动条）----
        render(0);
        const int total6 = static_cast<int>(order_.size());
        const int ms6 = MaxScroll();
        log += "books_total=" + std::to_string(total6) +
               " books_maxscroll=" + std::to_string(ms6) + " ";
        render(ms6);
        const int lastDrawn =
            bookRows_.empty() ? -1
                              : RowAt(widgets::Point(ContentX() + S(8),
                                              bookRows_.back().y + BookRowH() / 2));
        log += "books_last_row=" + std::to_string(lastDrawn) +
               " books_last_expected=" + std::to_string(total6 - 1) +
               " books_rows_drawn=" + std::to_string(bookRows_.size()) + " ";
        render(0);

        // ---- 行高定值：BookRowH == 36 && TableHeaderH == 36；800 窗一屏行数 ----
        set_size(1280, 800);
        SetPage(kBooks);
        render(0);
        int fullRows = 0, anyRows = 0;
        for (int i = 0; i < static_cast<int>(order_.size()); ++i) {
            const int t = BookRowTop(i);
            if (t >= ContentTop() && t + BookRowH() <= ContentTop() + ViewH()) ++fullRows;
            if (t + BookRowH() > ContentTop() && t < ContentTop() + ViewH()) ++anyRows;
        }
        log += "bookrowh=" + std::to_string(BookRowH()) +
               " bookrowpad=" + std::to_string(BookRowPad()) +
               " tableheaderh=" + std::to_string(TableHeaderH()) +
               " rows_full_1280x800=" + std::to_string(fullRows) +
               " rows_any_1280x800=" + std::to_string(anyRows) + " ";
        set_size(1000, 740);

        // ---- D7：书目第 30 行下钻 → Esc 回来处页，页/滚动/选中/排序都不许丢 ----
        if (static_cast<int>(order_.size()) > 30) {
            SetPage(kBooks);
            render(0);
            cursorBookRow_ = 30;
            sortCol_ = ColDur;
            sortDesc_ = false;
            BuildBookOrder();
            render(0);
            const int row30Scroll = std::max(0, 30 * BookRowH() - S(40));
            scroll_ = std::clamp(row30Scroll, 0, MaxScroll());
            render(scroll_);
            cursorBookRow_ = 30;
            const std::string keyBefore = BookKeyAtRow(30);
            const int scrollBefore2 = scroll_;
            const int meta30 = RowMetaIndex(30);
            if (meta30 >= 0) SelectBook(meta30, true);   // 下钻到章节页
            const int pageAfterDrill = pageId_;
            HandleKey(SDLK_ESCAPE, false, false);         // Esc 回来处
            const int pageAfterEsc = pageId_;
            const int scrollAfterEsc = scroll_;
            const std::string keyAfterEsc = BookKeyAtRow(cursorBookRow_);
            log += "d7_drill_page=" + std::to_string(pageAfterDrill) +
                   " d7_esc_page=" + std::to_string(pageAfterEsc) +
                   " d7_scroll_before=" + std::to_string(scrollBefore2) +
                   " d7_scroll_after=" + std::to_string(scrollAfterEsc) +
                   " d7_scroll_delta=" + std::to_string(scrollAfterEsc - scrollBefore2) +
                   " d7_same_book=" + std::to_string(!keyBefore.empty() && keyBefore == keyAfterEsc ? 1 : 0) +
                   " d7_sort_col=" + std::to_string(sortCol_) +
                   " d7_sort_desc=" + std::to_string(sortDesc_ ? 1 : 0) + " ";
            // 概览直进章节页 → Esc 回概览
            SetPage(kOverview);
            const int metaO = RowMetaIndex(0);
            if (metaO >= 0) SelectBook(metaO, true);
            const int drillFromOverview = pageId_;
            HandleKey(SDLK_ESCAPE, false, false);
            log += "d7_overview_drill=" + std::to_string(drillFromOverview) +
                   " d7_overview_esc=" + std::to_string(pageId_) + " ";
            SetPage(kBooks);
            render(0);
        }

        // ---- 缺陷 10：书目页焦点站数 / 列表站行为 ----
        SetPage(kBooks);
        render(0);
        const int bookFocusCount = focus_count();
        focusIdx_ = kNavCount - 1;                 // 停在最后一个导航站
        HandleKey(SDLK_TAB, false, false);          // → 表头站
        const int tabHeader = focusIdx_;
        HandleKey(SDLK_TAB, false, false);          // → 列表站
        const int tabList = focusIdx_;
        const int cursorOnTab = cursorBookRow_;
        std::string downSeq;
        for (int k = 0; k < 3; ++k) {
            HandleKey(SDLK_DOWN, false, false);
            if (!downSeq.empty()) downSeq += ",";
            downSeq += std::to_string(cursorBookRow_);
        }
        HandleKey(SDLK_END, false, false);
        const int cursorEnd = cursorBookRow_;
        HandleKey(SDLK_HOME, false, false);
        const int cursorHome = cursorBookRow_;
        HandleKey(SDLK_PAGEDOWN, false, false);
        const int cursorPage = cursorBookRow_;
        log += "bookfocus_count=" + std::to_string(bookFocusCount) +
               " tab_header=" + std::to_string(tabHeader) +
               " tab_list=" + std::to_string(tabList) +
               " list_cursor_tab=" + std::to_string(cursorOnTab) +
               " list_down3=" + downSeq +
               " list_end=" + std::to_string(cursorEnd) +
               " list_home=" + std::to_string(cursorHome) +
               " list_pagedown=" + std::to_string(cursorPage) + " ";

        // ---- 缺陷 11：行焦点环的像素证据（环色 = focus_ring token；厚度与外扩按像素量）----
        struct RingStat { int px; int thick; int top_dy; };
        auto ring_measure = [&](int focus, bool chapters) -> RingStat {
            focusIdx_ = focus;
            const std::vector<unsigned char> px = dump_rgb(0);
            const int rowH = chapters ? ChapterRowH() : BookRowH();
            const int rowTop = chapters ? ContentTop() + S(4) : BookRowTop(0);
            const int rx0 = std::max(0, ContentX() - S(3));
            const int rx1 = std::min(1000, ContentX() + ContentW() + S(3));
            const int ry0 = std::max(0, rowTop - S(3));
            const int ry1 = std::min(740, rowTop + rowH + S(3));
            const widgets::Color ring = Col(theme::current().focus_ring);
            const unsigned char* pix = px.data();   // RGB 三字节平铺
            const int iw = 1000;
            auto isRing = [&](int x, int y) {
                if (!pix) return false;
                const unsigned char* q = pix + (static_cast<std::size_t>(y) * iw + x) * 3;
                return std::abs(static_cast<int>(q[0]) - ring.r) <= 8 &&
                       std::abs(static_cast<int>(q[1]) - ring.g) <= 8 &&
                       std::abs(static_cast<int>(q[2]) - ring.b) <= 8;
            };
            RingStat st{0, 0, 999};
            const int xc = ContentX() + ContentW() / 2;
            int run = 0;
            for (int y = ry0; y < ry1; ++y) {
                for (int x = rx0; x < rx1; ++x) {
                    if (isRing(x, y)) {
                        ++st.px;
                        if (st.top_dy == 999) st.top_dy = y - rowTop;
                    }
                }
                if (xc > rx0 && xc < rx1) {
                    run = isRing(xc, y) ? run + 1 : 0;
                    st.thick = std::max(st.thick, run);
                }
            }
            return st;
        };
        SetPage(kChapters);
        render(0);
        const RingStat chapRingOn = ring_measure(1, true);
        const RingStat chapRingOff = ring_measure(-1, true);
        SetPage(kBooks);
        scroll_ = 0;
        cursorBookRow_ = 0;   // 环画在「列表站的当前行」上：量第 0 行，别量视口外的行
        render(0);
        const RingStat bookRingOn = ring_measure(kNavCount + 1, false);
        const RingStat bookRingOff = ring_measure(-1, false);
        log += "chap_ring_px_on=" + std::to_string(chapRingOn.px) +
               " chap_ring_px_off=" + std::to_string(chapRingOff.px) +
               " chap_ring_thick=" + std::to_string(chapRingOn.thick) +
               " chap_ring_top_dy=" + std::to_string(chapRingOn.top_dy) +
               " book_ring_px_on=" + std::to_string(bookRingOn.px) +
               " book_ring_px_off=" + std::to_string(bookRingOff.px) +
               " book_ring_thick=" + std::to_string(bookRingOn.thick) +
               " book_ring_top_dy=" + std::to_string(bookRingOn.top_dy) + " ";

        // ---- 缺陷 8：柱顶数值的抽稀计划（与绘制同一变量，窄窗不得整排消失）----
        (void)dump_rgb(0);   // 概览页：把 hourBars_ 与柱宽算出来
        const int hourW = ContentW();
        const int bw8 = std::max(S(4), (hourW - 23 * S(4)) / 24);
        const int pitch8 = bw8 + S(4);
        log += "hour_bar_pitch=" + std::to_string(pitch8) + " ";

        // ---- 缺陷 4：点「时长」表头必须真的换首行（行序变了，不只是箭头）----
        sortCol_ = ColDur;
        sortDesc_ = true;
        BuildBookOrder();
        render(0);
        const std::string firstA = BookKeyAtRow(0);
        int64_t minUs = -1, maxUs = -1;
        for (const auto& b : stats_.perBook.books) {
            if (minUs < 0 || b.us < minUs) minUs = b.us;
            if (b.us > maxUs) maxUs = b.us;
        }
        OnLeftUp(widgets::Point(bookHdrRects_[2].x + S(2), bookHdrRects_[2].y + S(2)));
                render(0);
        const std::string firstB = BookKeyAtRow(0);
        const int bi0 = order_.empty() ? -1 : order_[0];
        const int64_t firstUs = bi0 >= 0 ? stats_.perBook.books[static_cast<std::size_t>(bi0)].us : -1;
        log += "sort_first_changed=" + std::to_string(firstA != firstB ? 1 : 0) +
               " sort_asc=" + std::to_string(sortDesc_ ? 0 : 1) +
               " sort_first_us=" + std::to_string(firstUs) +
               " sort_min_us=" + std::to_string(minUs) +
               " sort_max_us=" + std::to_string(maxUs) + " ";

        // ---- 缺陷 5：排序后行光标与选中书都不许跳行 ----
        if (!order_.empty()) {
            const int meta3 = RowMetaIndex(std::min<int>(3, static_cast<int>(order_.size()) - 1));
            if (meta3 >= 0) SelectBook(meta3, false);
            SetPage(kBooks);
            render(0);
            cursorBookRow_ = std::min<int>(3, static_cast<int>(order_.size()) - 1);
            const std::string cursorKeyBefore = BookKeyAtRow(cursorBookRow_);
            const std::string selBefore = selectedPath_;
                        render(0);
            const std::string cursorKeyAfter = BookKeyAtRow(cursorBookRow_);
            log += "sort_cursor_row=" + std::to_string(cursorBookRow_) +
                   " sort_cursor_same=" + std::to_string(cursorKeyBefore == cursorKeyAfter ? 1 : 0) +
                   " sort_selected_same=" + std::to_string(selBefore == selectedPath_ ? 1 : 0) + " ";
        }

        // ---- 进章节页：挑一本有章节记录的书 ----
        testNoClose_ = true;
        int chRows = 0;
        for (int r = 0; r < std::min<int>(5, static_cast<int>(order_.size())) && chRows == 0; ++r) {
            const int meta = RowMetaIndex(r);
            if (meta < 0) continue;
            SelectBook(meta, true);      // 切页 + 同步装章节
            chRows = static_cast<int>(chapterOrder_.size());
        }
        log += "ch_rows=" + std::to_string(chRows) + " ";

        if (chRows > 1) {
            const int target = std::min(30, std::max(2, chRows / 3));
            // ---- 缺陷 3：滚到第 N 行后排序，排序前视口首行那章必须仍在视野内、且仍被选中 ----
            cursorChRow_ = -1;
            render(target * ChapterRowH());
            const int anchorRow = ChapterFirstVisibleRow();
            const int anchorSpine = ChapterSpineAtRow(anchorRow);
            OnLeftUp(widgets::Point(chCols_.c[1].x + S(10), HeaderH() + TableHeaderH() / 2));
                        render(scroll_);
            int newRow = -1;
            for (int i = 0; i < chRows; ++i) {
                if (ChapterSpineAtRow(i) == anchorSpine) { newRow = i; break; }
            }
            const int top = ContentTop() + S(4) + newRow * ChapterRowH() - scroll_;
            const bool inView = newRow >= 0 && top >= ContentTop() &&
                                top + ChapterRowH() <= ContentTop() + ViewH();
            log += "ch_anchor_spine=" + std::to_string(anchorSpine) +
                   " ch_anchor_row_before=" + std::to_string(anchorRow) +
                   " ch_anchor_row_after=" + std::to_string(newRow) +
                   " ch_anchor_in_view=" + std::to_string(inView ? 1 : 0) +
                   " ch_anchor_selected=" + std::to_string(cursorChRow_ == newRow ? 1 : 0) + " ";

            // ---- 缺陷 2：Tab 到章节行 Enter 与行光标 Enter 必须跳到同一章 ----
            const int frow = std::min(target, chRows - 1);
            cursorChRow_ = frow;
            jumpReqRow_ = -1; jumpReqSpine_ = -1; jumpCalls_ = 0;
            HandleKey(SDLK_RETURN, false, false);
            const int cursorReqRow = jumpReqRow_;
            const int cursorReqSpine = jumpReqSpine_;
            const int cursorCalls = jumpCalls_;
            cursorChRow_ = frow;
            focusIdx_ = 1;                     // 焦点顺序：0=返回键，1=章节列表站（行光标选行）
            jumpReqRow_ = -1; jumpReqSpine_ = -1; jumpCalls_ = 0;
            HandleKey(SDLK_RETURN, false, false);
            const int focusReqRow = jumpReqRow_;
            const int focusReqSpine = jumpReqSpine_;
            const int focusCalls = jumpCalls_;
            const bool same = focusCalls == 1 && cursorCalls == 1 && focusReqRow == cursorReqRow &&
                              focusReqSpine == cursorReqSpine;
            // ---- 缺陷 9：点行跳章四步链（命中行 → 行数据里的章 → 跳转实参 → 真实落点）----
            render(0);
            auto pump = [](int ms) {
                const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
                do {
                    widgets::App::instance().yield();
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                } while (std::chrono::steady_clock::now() < until);
            };
            int spineBefore9 = -1;
            if (ui_portable::g_host.active) spineBefore9 = ui_portable::g_host.active->cur_spine;
            const int probeRow9 = std::min(11, chRows - 1);
            const widgets::Point cp9(ContentX() + S(60),
                              ContentTop() + S(4) + probeRow9 * ChapterRowH() + ChapterRowH() / 2);
            const int hitRow9 = RowAt(cp9);
            const int dataSpine9 = ChapterSpineAtRow(hitRow9);
            jumpReqRow_ = -1; jumpReqSpine_ = -1; jumpCalls_ = 0;
            jumpOk_ = 0;
            jumpFail_ = 0;
            const int hitEnabled9 = ChapterLocatable(hitRow9) ? 1 : 0;
            {
                OnLeftUp(cp9);
                            }
            const int reqRow9 = jumpReqRow_;
            const int reqSpine9 = jumpReqSpine_;
            const int calls9 = jumpCalls_;
            const int ok9 = jumpOk_;
            const int fail9 = jumpFail_;
            pump(400);
            int spineAfter9 = -1;
            if (ui_portable::g_host.active) spineAfter9 = ui_portable::g_host.active->cur_spine;
            // 第二次点击（此时目标书已开）：若这次落点正确，说明丢在「开书与锚点的时序」，
            // 而不是命中 / 章索引映射。同一点同一行，唯一变量是「书是不是已经开着」。
            const int hitRow9b = RowAt(cp9);
            jumpReqRow_ = -1; jumpReqSpine_ = -1; jumpCalls_ = 0;
            {
                OnLeftUp(cp9);
                            }
            const int reqSpine9b = jumpReqSpine_;
            pump(600);
            int spineAfter9b = -1;
            int activeSpines9 = -1;
            bool activeIsTarget = false;
            if (ui_portable::g_host.active) {
                spineAfter9b = ui_portable::g_host.active->cur_spine;
                if (ui_portable::g_host.active->book) {
                    activeSpines9 =
                        static_cast<int>(ui_portable::g_host.active->book->get_spine().size());
                    activeIsTarget =
                        ui_portable::g_host.active->book->get_book_path() == selectedPath_;
                }
            }
            // 决定性对照：找一行「spineId < 本书 spine 数」的章节，同一条点击路径再走一次。
            int lowRow9 = -1, lowSpine9 = -1, lowAfter9 = -1;
            int lowOk9 = 0, lowFail9 = 0;
            {
                // 对照行：一行「可定位」的章（判定与绘制/命中同一函数），验证跳转本身没坏。
                for (int i = 0; i < chRows; ++i) {
                    if (ChapterLocatable(i)) {
                        lowRow9 = i;
                        lowSpine9 = ChapterSpineAtRow(i);
                        break;
                    }
                }
                if (lowRow9 >= 0 && lowRow9 * ChapterRowH() < ViewH() - S(8)) {
                    const widgets::Point lp(ContentX() + S(60),
                                     ContentTop() + S(4) + lowRow9 * ChapterRowH() +
                                         ChapterRowH() / 2);
                    jumpOk_ = 0;
                    jumpFail_ = 0;
                    OnLeftUp(lp);
                                        lowOk9 = jumpOk_;
                    lowFail9 = jumpFail_;
                    pump(600);
                    if (ui_portable::g_host.active) lowAfter9 = ui_portable::g_host.active->cur_spine;
                }
            }
            std::error_code fec;
            log += "chclick_row=" + std::to_string(probeRow9) +
                   " chclick_hit=" + std::to_string(hitRow9) +
                   " chclick_data_spine=" + std::to_string(dataSpine9) +
                   " chclick_req=" + std::to_string(reqRow9) + ":" + std::to_string(reqSpine9) +
                   " chclick_calls=" + std::to_string(calls9) +
                   " chclick_spine_before=" + std::to_string(spineBefore9) +
                   " chclick_spine_after=" + std::to_string(spineAfter9) +
                   " chclick_hit_enabled=" + std::to_string(hitEnabled9) +
                   " chclick_jump_ok=" + std::to_string(ok9) +
                   " chclick_jump_fail=" + std::to_string(fail9) +
                   " chclick_book_on_disk=" +
                   std::to_string(std::filesystem::exists(plat::fs_path_from_utf8(selectedPath_), fec) ? 1 : 0) +
                   " chclick2_hit=" + std::to_string(hitRow9b) +
                   " chclick2_req_spine=" + std::to_string(reqSpine9b) +
                   " chclick2_spine_after=" + std::to_string(spineAfter9b) +
                   " chclick_active_spines=" + std::to_string(activeSpines9) +
                   " chclick_active_is_target=" + std::to_string(activeIsTarget ? 1 : 0) +
                   " chclick_low_row=" + std::to_string(lowRow9) +
                   " chclick_low_data_spine=" + std::to_string(lowSpine9) +
                   " chclick_low_spine_after=" + std::to_string(lowAfter9) +
                   " chclick_low_hit_enabled=" + std::to_string(lowRow9 >= 0 ? 1 : 0) +
                   " chclick_low_jump_ok=" + std::to_string(lowOk9) +
                   " chclick_low_jump_fail=" + std::to_string(lowFail9) + " ";
            log += "chfocus_row=" + std::to_string(frow) +
                   " cursor_req=" + std::to_string(cursorReqRow) + ":" +
                   std::to_string(cursorReqSpine) +
                   " focus_req=" + std::to_string(focusReqRow) + ":" +
                   std::to_string(focusReqSpine) +
                   " focus_page=" + std::to_string(pageId_) +
                   " chfocus_same=" + std::to_string(same ? 1 : 0) + " ";
        }
        return log + "\n";
    }

    std::string RunInputTest()
    {
        (void)dump_rgb(0);
        std::string log;
        log += "focus_count=" + std::to_string(focus_count()) + " ";

        std::string order;
        for (int i = 0; i < std::min(focus_count() + 1, 8); ++i) {
            HandleKey(SDLK_TAB, false, false);
            if (!order.empty()) order += ">";
            order += std::to_string(focusIdx_);
        }
        log += "tab_order=" + order + " ";
        HandleKey(SDLK_TAB, true, false);   // Shift-Tab 反向
        log += "shift_tab=" + std::to_string(focusIdx_) + " ";

        focusIdx_ = 1;                     // 停到「近 30 天」再 Enter
        HandleKey(SDLK_RETURN, false, false);
        log += "enter_page=" + std::to_string(pageId_) + " days=" + std::to_string(days_) + " ";

        // hover：把指针放到第一个日历格 / 第一根有时长的柱子上，回读命中文案
        if (!calCells_.empty()) {
            const widgets::Rect& c = calCells_.front();
            UpdateHover(widgets::Point(c.x + 2, c.y + 2));
            log += "cal_hover=" + std::to_string(hoverCal_) + " hint=" + calHint_ + " ";
        } else {
            log += "cal_hover=none ";
        }
        if (!hourBars_.empty()) {
            const widgets::Rect& hb = hourBars_.back();
            UpdateHover(widgets::Point(hb.x + 2, hb.y + hb.height - S(6)));
            log += "hour_hover=" + std::to_string(hoverHour_) + " ";
        } else {
            log += "hour_hover=none ";
        }
        // ---- 章节页：键盘行光标 / 列头排序 / 点行跳到阅读位置 ----
        SetPage(kBooks);
        {
            const int meta0 = RowMetaIndex(0);
            if (meta0 >= 0) SelectBook(meta0, true);
        }
        (void)dump_rgb(0);
        log += "ch_rows=" + std::to_string(chapterOrder_.size()) + " ";
        if (!chapterOrder_.empty()) {
            std::string seq;
            int visible = 0;
            for (int k = 0; k < 10; ++k) {
                HandleKey(SDLK_DOWN, false, false);
                const bool inView = RowVisible(cursorChRow_);
                if (inView) ++visible;
                if (!seq.empty()) seq += ",";
                seq += std::to_string(cursorChRow_) + (inView ? "v" : "x");
            }
            log += "key10=" + seq + " key_visible=" + std::to_string(visible) + "/10 ";

            auto firstDur = [&]() {
                if (chapterOrder_.empty()) return int64_t{0};
                return chapters_[static_cast<std::size_t>(chapterOrder_[0])].us;
            };
            int64_t maxUs = 0, minUs = 0;
            for (std::size_t i = 0; i < chapters_.size(); ++i) {
                if (i == 0 || chapters_[i].us > maxUs) maxUs = chapters_[i].us;
                if (i == 0 || chapters_[i].us < minUs) minUs = chapters_[i].us;
            }
            auto clickDurHeader = [&]() {
                OnLeftUp(widgets::Point(chCols_.c[1].x + S(10), HeaderH() + TableHeaderH() / 2));
                            };
            if (chSortCol_ != 1 || !chSortDesc_) clickDurHeader();
            const int64_t descFirst = firstDur();
            const bool descSorted = chSortDesc_;
            clickDurHeader();
            const int64_t ascFirst = firstDur();
            const bool ascSorted = chSortDesc_;
            log += "sort_desc=" + std::to_string(descSorted ? 1 : 0) + " first=" +
                   std::to_string(descFirst) + " max=" + std::to_string(maxUs) +
                   " sort_asc=" + std::to_string(ascSorted ? 0 : 1) + " first2=" +
                   std::to_string(ascFirst) + " min=" + std::to_string(minUs) + " ";

            testNoClose_ = true;
            int spineBefore = -1;
            float scrollBefore = -1.0f;
            if (ui_portable::g_host.active) {
                spineBefore = ui_portable::g_host.active->cur_spine;
                scrollBefore = ui_portable::g_host.active->scroll_y;
            }
            // 挑一行**看得见且不是当前章**的：同一章不动等于恒真，不能当判据。
            const int total = static_cast<int>(chapterOrder_.size());
            const int span = std::max(1, (ViewH() - S(8)) / ChapterRowH());
            int rowIdx = -1;
            for (int k = 0; k < span && k < total && rowIdx < 0; ++k) {
                const int idx = (std::max(0, cursorChRow_) + k) % std::max(1, total);
                const int sp =
                    chapters_[static_cast<std::size_t>(chapterOrder_[static_cast<std::size_t>(idx)])].spineId;
                if (sp != spineBefore) rowIdx = idx;
            }
            if (rowIdx < 0) rowIdx = 0;
            const int expectSpine =
                chapters_[static_cast<std::size_t>(chapterOrder_[static_cast<std::size_t>(rowIdx)])].spineId;
            {
                const int rowH = ChapterRowH();
                OnLeftUp(widgets::Point(ContentX() + S(60),
                                       ContentTop() + S(4) + rowIdx * rowH + rowH / 2));
                            }
            int spineAfter = -1;
            float scrollAfter = -1.0f;
            if (ui_portable::g_host.active) {
                spineAfter = ui_portable::g_host.active->cur_spine;
                scrollAfter = ui_portable::g_host.active->scroll_y;
            }
            log += "jump_row=" + std::to_string(rowIdx) + " jump_expected=" +
                   std::to_string(expectSpine) + " jump_spine=" +
                   std::to_string(spineAfter) + " spine_before=" + std::to_string(spineBefore) +
                   " scroll_before=" + std::to_string(static_cast<int>(scrollBefore)) +
                   " scroll_after=" + std::to_string(static_cast<int>(scrollAfter)) + " ";
        }

        // 范围芯片：命中区 + 换档（芯片一度只画不响应，判据要落在「点得到 + 真换档」）。
        {
            const widgets::Rect r7 = rangeRects_[0];
            const widgets::Point p7(r7.x + r7.width / 2, r7.y + r7.height / 2);
            log += "range_hit=" + std::to_string(ButtonAt(p7)) + " ";
            const int before = days_;
            // 真事件派发（不是直接调 SetRange）：走的就该是鼠标抬起那条路。
            OnLeftUp(p7);
                        log += "range_days_before=" + std::to_string(before) +
                   " range_days_after=" + std::to_string(days_) +
                   " range_sel=" + std::to_string(range_) + " ";
        }
        return log + "\n";
    }

    // SIMP-79 判据：横扫 rows 行书目行时，悬停路径实际发出多少次重绘。
    std::string RunHoverSweepTest(int rows)
    {
        if (rows <= 0) rows = 20;
        SetPage(kBooks);
        const widgets::Size sz(1000, 740);
        (void)dump_rgb(0);
        hoverRow_ = -1;
        repaintRequests_ = 0;
        const int count = std::min<int>(rows, static_cast<int>(bookRows_.size()));
        int changes = 0;
        const auto began = std::chrono::steady_clock::now();
        for (int i = 0; i < count; ++i) {
            const widgets::Rect& r = bookRows_[static_cast<std::size_t>(i)];
            const int before = hoverRow_;
            UpdateHover(widgets::Point(r.x + S(4), r.y + S(4)));
            if (hoverRow_ != before) ++changes;
        }
        const int64_t elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::steady_clock::now() - began).count();
        char buf[256];
        std::snprintf(buf, sizeof(buf),
                      "rows=%d hover_changes=%d refresh_calls=%lld elapsed_ms=%lld\n",
                      count, changes, static_cast<long long>(repaintRequests_),
                      static_cast<long long>(elapsed));
        return buf;
    }

    // SIMP-79 判据：书目页连续 frames 帧里，书名回填的全库比较次数。
    std::string RunTitleMapTest(int frames)
    {
        if (frames <= 0) frames = 1;
        SetPage(kBooks);
        const widgets::Size sz(1000, 740);
        widgets::Bitmap bmp(sz.x, sz.y);
        const std::size_t rowsBefore = bookRows_.size();
        int perFrame = 0;
        titleLookups_ = 0;
        titleMetaComparisons_ = 0;
        for (int i = 0; i < frames; ++i) {
            (void)dump_rgb(0);
            if (i == 0)
                perFrame = static_cast<int>(bookRows_.size() - rowsBefore);
        }
        char buf[512];
        std::snprintf(buf, sizeof(buf),
                      "frames=%d books=%d rows=%d lookups=%lld meta_comparisons=%lld\n",
                      frames, static_cast<int>(stats_.meta.books.size()), perFrame,
                      static_cast<long long>(titleLookups_),
                      static_cast<long long>(titleMetaComparisons_));
        return buf;
    }

    bool RenderForDump(widgets::Canvas& dc, int scroll_y)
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

    void RenderTo(widgets::Canvas& dc)
    {
        const widgets::Size sz = client_size();
        const theme::ThemeTokens& t = theme::current();
        draw::Canvas cv(dc);

        dc.clear(Col(t.window_bg));

        // 空态按钮的命中区每帧重算：这一帧不是空态，就不能留上一帧的按钮可点。
        btnEmpty_ = widgets::Rect();
        emptyAct_ = EmptyNone;

        if (!Narrow()) DrawSidebar(cv, sz, t);
        DrawHeader(cv, dc, sz, t);
        if (Narrow()) DrawNavStrip(cv, sz, t);
        if (pageId_ == kChapters) DrawTableHeader(cv, sz, t);

        const int top = ContentTop();
        // 裁剪区到页脚上沿为止：否则滚动内容会画到页脚细线与那行 11/16 ink3 上（实测 480
        // 宽时「读速」卡压住「记录只在本机」）。页脚自己画在裁剪区之外。
        dc.set_clip(widgets::Rect(0, top, sz.x,
                                  std::max(0, sz.y - FooterH() - S(16) - top)));
        if (loading_) {
            const std::string msg = days_ == 0 ? Tr("stats.loading.all", "正在统计全部记录")
                                               : Tr("stats.loading", "正在统计…");
            const widgets::Font lf = draw::FontPx(design_metrics::kFontBody);
            const widgets::Size lm = cv.Measure(U8(msg), lf);
            cv.Text(U8(msg), ContentX() + (ContentW() - lm.x) / 2,
                    ContentTop() + ViewH() / 2 - lm.y / 2, lf, Col(t.text_secondary));
        } else switch (pageId_) {
        case kOverview: DrawOverview(cv, t); break;
        case kBooks: DrawBooksPage(cv, t); break;
        case kChapters: DrawChapters(cv, sz, t); break;
        case kRhythm: DrawRhythmPage(cv, t); break;
        default: break;
        }
        dc.clear_clip();

        DrawScrollbar(cv, t);
        DrawFooter(cv, sz, t);
    }

private:
    // ---------------- 几何 ----------------
    int S(int v) const
    {
        return static_cast<int>(v * plat::ui_scale_factor() + 0.5);
    }
    // 窄窗（<680，design-spec §10「并排改堆叠」）：左栏导航换成顶栏下方一行横排页签，
    // 导出按钮属「次级 chrome」先收（§10 第 2 条），内容边距降到 20。
    bool Narrow() const { return client_size().x < S(680); }
    int SidebarW() const { return Narrow() ? 0 : S(198); }
    int HeaderH() const { return S(60); }          // design-spec §3：顶栏高 60
    int NavStripH() const { return Narrow() ? S(48) : 0; }
    int TableHeaderH() const { return S(36); }
    int BookRowH() const { return S(36); }   // 书目单册行高：绘制 / 命中 / 自测共用一处
    int BookRowPad() const { return S(6); }  // 行内上下 padding（文本顶距行顶）
    int ChapterRowH() const { return S(44); }
    // 章节页首行（与 DrawChapters 的 first 同一算式）：排序锚点时用它取「视口首行」。
    int ChapterFirstVisibleRow() const
    {
        const int rowH = ChapterRowH();
        return rowH > 0 ? std::max(0, (scroll_ - S(4)) / rowH) : 0;
    }
    // 章节页显示行 → 章标识（spineId）；越界 / 空表返回 -1。
    int ChapterSpineAtRow(int row) const
    {
        if (row < 0 || row >= static_cast<int>(chapterOrder_.size())) return -1;
        const int ci = chapterOrder_[static_cast<std::size_t>(row)];
        if (ci < 0 || ci >= static_cast<int>(chapters_.size())) return -1;
        return chapters_[static_cast<std::size_t>(ci)].spineId;
    }
    int ContentX() const { return Narrow() ? S(20) : SidebarW() + S(34); }
    int ContentW() const
    {
        return Narrow() ? std::max(S(240), client_size().x - 2 * S(20))
                        : std::max(S(240), client_size().x - ContentX() - S(28));
    }
    int ContentTop() const
    {
        return HeaderH() + NavStripH() + (pageId_ == kChapters ? TableHeaderH() : 0);
    }
    // 页脚（design-spec §6）：1 DIP border + 14 上距 + 一行 11/16 ink3。
    int FooterH() const { return S(1) + S(14) + S(16); }
    int ViewH() const
    {
        return std::max(1, client_size().y - ContentTop() - FooterH() - S(16));
    }
    int MaxScroll() const { return std::max(0, contentH_ - ViewH()); }

    int HeroH() const { return S(160); }
    int KpiH() const { return S(82); }
    int SecTitleH() const { return S(28); }
    int Chart7H() const { return S(176); }
    int TrendH() const { return S(146); }
    int HeatH() const { return S(204); }
    int HourH() const { return S(176); }

    void RecalcLayout()
    {
        if (Narrow()) {
            // 横排页签：等分整行，命中区就是可见区（不做隐形扩展，Fitts 只靠高度）。
            const int x = ContentX();
            const int w = ContentW();
            const int tw = w / kNavCount;
            for (int i = 0; i < kNavCount; ++i) {
                navRects_[i] = widgets::Rect(x + i * tw, HeaderH() + S(8), tw, S(32));
            }
        } else {
            int navTop = HeaderH() + S(28);
            for (int i = 0; i < kNavCount; ++i) {
                navRects_[i] = widgets::Rect(S(14), navTop + i * S(42), SidebarW() - S(28), S(38));
            }
        }
        // 空库没有可滚内容：判据是「空库帧里滚动条区与底色逐像素相同」。
        if (stats_.empty && !stats_bug_old()) {
            contentH_ = 0;
            scroll_ = 0;
            return;
        }
        switch (pageId_) {
        case kOverview:
            contentH_ = OverviewHeight();
            break;
        case kBooks:
            contentH_ = BooksPageHeight();
            break;
        case kRhythm:
            contentH_ = RhythmPageHeight();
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
    // 键盘焦点顺序 = 视觉顺序。书目页的列表整体只占一个 Tab 站（438 本时逐行给站
    // 意味着键盘用户按 442 次才出表）；表头另占一个站，Enter 换列 / Shift+Enter 翻转方向。
    // 概览 / 节律页没有行级可点元素，只留导航站（原先按 PerBookRows() 给了 8 个死站）。
    int focus_count() const
    {
        // 章节页与书目页同口径：返回键 0 + 列表站 1（整表一个 Tab 站，行用 ↑↓ 选）；
        // 逐章给站时 100 章要按 100 次 Tab 才出表。
        if (pageId_ == kChapters) return 2;
        if (pageId_ == kBooks) return kNavCount + 2;   // 导航 + 表头站 + 列表站
        return kNavCount;
    }

    // 列表站 = 书目的最后一个焦点位，承载 ↑↓ / Home / End / PageUp / PageDown。
    bool ListStationFocused() const { return pageId_ == kBooks && focusIdx_ == kNavCount + 1; }
    bool ChapterStationFocused() const { return pageId_ == kChapters && focusIdx_ == 1; }

    void ActivateFocus()
    {
        if (focusIdx_ < 0) return;
        if (pageId_ == kChapters) {
            // 焦点顺序 = 返回键(0) + 列表站(1)。列表站上 Enter 跳行光标所在章（未选行时落第一行）。
            if (focusIdx_ >= 1) {
                if (!stats_bug_old()) ActivateChapterRow(cursorChRow_ >= 0 ? cursorChRow_ : 0);
                return;
            }
            SetPage(kOverview);
            return;
        }
        if (focusIdx_ < kNavCount) {
            SetPage(kNavOrder[focusIdx_]);
            return;
        }
        if (pageId_ != kBooks) return;
        if (focusIdx_ == kNavCount) {
            // 表头站：Enter 换下一列（与点表头同一条路径，方向默认降序）。
            const int cur = sortCol_ == ColTitle ? 0 : (sortCol_ == ColPct ? 1 : 2);
            SortBooksBy(bookSortCols_[(cur + 1) % 3]);
            return;
        }
        // 列表站：Enter 下钻行光标所在的书；没有行光标就落到第一行。
        const int row = cursorBookRow_ >= 0 ? cursorBookRow_ : 0;
        const int meta = RowMetaIndex(row);
        if (meta >= 0) {
            cursorBookRow_ = row;
            SelectBook(meta, true);
        }
    }

    int MetaIndexFor(const std::string& key) const
    {
        for (std::size_t i = 0; i < stats_.meta.books.size(); ++i) {
            if (stats_.meta.books[i].path == key) return static_cast<int>(i);
        }
        return -1;
    }

    // 显示行 → 该行那本书的标识（book_key）；越界返回空串。
    std::string BookKeyAtRow(int row) const
    {
        if (row < 0 || row >= static_cast<int>(order_.size())) return {};
        const int bi = order_[static_cast<std::size_t>(row)];
        if (bi < 0 || bi >= static_cast<int>(stats_.perBook.books.size())) return {};
        return stats_.perBook.books[static_cast<std::size_t>(bi)].book_key;
    }

    // 显示行 → meta 索引（下钻 / 章节页都要它）。这一行没有 meta 记录时返回 -1。
    int RowMetaIndex(int row) const
    {
        const std::string key = BookKeyAtRow(row);
        return key.empty() ? -1 : MetaIndexFor(key);
    }

    // 显示行序：order_[显示行] = stats_.perBook.books 下标。绘制与命中共用这一份；
    // 原先排序写 order_（meta 表）、书目页却直接遍历 perBook.books ⇒ 点表头只有箭头动。
    void BuildBookOrder()
    {
        const auto& books = stats_.perBook.books;
        order_.resize(books.size());
        std::iota(order_.begin(), order_.end(), 0);
        auto cmpInt64 = [](int64_t a, int64_t b) { return a < b ? -1 : (a > b ? 1 : 0); };
        std::sort(order_.begin(), order_.end(), [&](int ia, int ib) {
            const readstats::BookTotals& a = books[static_cast<std::size_t>(ia)];
            const readstats::BookTotals& b = books[static_cast<std::size_t>(ib)];
            int c = 0;
            switch (sortCol_) {
            case ColTitle:
                c = cmp_no_case(widgets::to_wide(BookTitle(a.book_key)),
                                widgets::to_wide(BookTitle(b.book_key)));
                break;
            case ColPct:
            case ColDur:   c = cmpInt64(a.us, b.us); break;
            case ColOpens: c = (a.sessions > b.sessions) - (a.sessions < b.sessions); break;
            case ColAvg:
                c = cmpInt64(a.sessions > 0 ? a.us / a.sessions : 0,
                             b.sessions > 0 ? b.us / b.sessions : 0);
                break;
            case ColLast:  c = cmpInt64(a.last_us, b.last_us); break;
            default:       c = cmpInt64(a.us, b.us); break;
            }
            if (c == 0) return ia < ib;
            return sortDesc_ ? c > 0 : c < 0;
        });
    }

    // 章节时长聚合同样走线程（20 万行实测 189 ms，单次点击也不该堵 UI）。
    // 章节列表是否需要重取：换书，或这本书的写入序变了（读了新章节）。
    // 旧实现只看 loadedPath_ => 「读完一章回统计页」拿到旧值。
    bool ChaptersStale() const
    {
        if (loadedPath_ != selectedPath_) return true;
        if (selectedPath_.empty()) return false;
        return chapter_stats::needs_reload(
            loadedPath_, selectedPath_, loadedChapterEpoch_,
            chapter_stats::book_epoch(ui_portable::resolve_data_dir(), selectedPath_));
    }

    void LoadChapters()
    {
        chapters_.clear();
        chapterOrder_.clear();
        chaptersTotalSec_ = 0;
        loadedPath_ = selectedPath_;
        loadedChapterEpoch_ = -1;
        if (selectedPath_.empty()) return;
        if (forceSync_) { LoadChaptersNow(selectedPath_); return; }
        const std::string path = selectedPath_;
        const std::string dir = ui_portable::resolve_data_dir();
        const int gen = chapterGate_.next();
        auto alive = alive_;
        std::thread([this, path, dir, gen, alive]() {
            std::vector<chapter_stats::ChapterDuration> list =
                chapter_stats::load_for_book(dir, path);
            if (!alive->load()) return;
            widgets::App::instance().post([this, path, gen, alive, list = std::move(list)]() mutable {
                if (!alive->load() || !chapterGate_.accept(gen)) return;
                loadedPath_ = path;
                loadedChapterEpoch_ = chapter_stats::book_epoch(
                    ui_portable::resolve_data_dir(), path);
                chapters_ = std::move(list);
                chaptersTotalSec_ = 0;
                for (const auto& ch : chapters_) chaptersTotalSec_ += ch.sec;
                BuildChapterOrder();
                RecalcLayout();
                invalidate();
            });
        }).detach();
    }

    void LoadChaptersNow(const std::string& path)
    {
        loadedChapterEpoch_ = chapter_stats::book_epoch(ui_portable::resolve_data_dir(), path);
        chapters_ = chapter_stats::load_for_book(ui_portable::resolve_data_dir(), path);
        chaptersTotalSec_ = 0;
        for (const auto& ch : chapters_) chaptersTotalSec_ += ch.sec;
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
                c = cmp_no_case(widgets::to_wide(ChapterTitle(a)), widgets::to_wide(ChapterTitle(b)));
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
        if (stats_.meta.books.empty()) {
            selectedBook_ = -1;
            selectedPath_.clear();
            loadedPath_.clear();
            chapters_.clear();
            chapterOrder_.clear();
            chaptersTotalSec_ = 0;
            return;
        }
        int found = -1;
        if (!selectedPath_.empty()) {
            for (std::size_t i = 0; i < stats_.meta.books.size(); ++i) {
                if (stats_.meta.books[i].path == selectedPath_) { found = static_cast<int>(i); break; }
            }
        }
        if (found < 0 && ui_portable::g_host.active && ui_portable::g_host.active->book &&
            !ui_portable::g_host.active->homeActive) {
            const std::string activePath = ui_portable::g_host.active->book->get_book_path();
            if (!activePath.empty()) {
                for (std::size_t i = 0; i < stats_.meta.books.size(); ++i) {
                    if (stats_.meta.books[i].path == activePath) { found = static_cast<int>(i); break; }
                }
            }
        }
        if (found < 0) found = RowMetaIndex(0);
        if (found < 0) found = 0;
        selectedBook_ = found;
        const std::string path = stats_.meta.books[static_cast<std::size_t>(found)].path;
        if (selectedPath_ != path) {
            selectedPath_ = path;
            loadedPath_.clear();
            chSortCol_ = 1;
            chSortDesc_ = true;
        }
        if (ChaptersStale()) LoadChapters();
    }

    void SelectBook(int idx, bool switchPage)
    {
        if (idx < 0 || idx >= static_cast<int>(stats_.meta.books.size())) return;
        selectedBook_ = idx;
        selectedPath_ = stats_.meta.books[static_cast<std::size_t>(idx)].path;
        loadedPath_.clear();
        loadedChapterEpoch_ = -1;
        chSortCol_ = 1;
        chSortDesc_ = true;
        LoadChapters();
        if (switchPage) SetPage(kChapters);
        else { scroll_ = 0; RecalcLayout(); invalidate(); }
    }

    void SortBooksBy(int col)
    {
        if (col < ColTitle || col > ColLast) return;
        if (sortCol_ == col) sortDesc_ = !sortDesc_;
        else { sortCol_ = col; sortDesc_ = (col != ColTitle); }
        // 锚点按「书标识」记，不按行号：排序后把同一本书滚回视野顶部，行光标跟着它走。
        const int anchorRow = cursorBookRow_ >= 0 ? cursorBookRow_ : BookFirstVisibleRow();
        const std::string anchorKey = BookKeyAtRow(anchorRow);
        BuildBookOrder();
        RecalcLayout();
        selectedBook_ = -1;
        if (!selectedPath_.empty()) {
            for (std::size_t i = 0; i < stats_.meta.books.size(); ++i) {
                if (stats_.meta.books[i].path == selectedPath_) { selectedBook_ = static_cast<int>(i); break; }
            }
        }
        if (selectedBook_ < 0) selectedPath_.clear();
        if (stats_bug_old()) {
            scroll_ = 0;   // 反臂：排序即回顶部（视口首行那本书被换成别的书）
        } else {
            for (int i = 0; i < static_cast<int>(order_.size()); ++i) {
                if (BookKeyAtRow(i) == anchorKey) {
                    cursorBookRow_ = i;
                    scroll_ = std::clamp(BooksFirstRowY() - ContentTop() + i * BookRowH(), 0,
                                         MaxScroll());
                    break;
                }
            }
        }
        hoverRow_ = -1;
        invalidate();
    }

    void SortChaptersBy(int col)
    {
        if (col < 0 || col > 3) return;
        if (chSortCol_ == col) chSortDesc_ = !chSortDesc_;
        else { chSortCol_ = col; chSortDesc_ = (col != 0); }
        // 与书目页同一套：按章节标识（spineId）锚定，排序后回到视野顶部并保持选中。
        const int anchorRow = cursorChRow_ >= 0 ? cursorChRow_ : ChapterFirstVisibleRow();
        const int anchorSpine = ChapterSpineAtRow(anchorRow);
        BuildChapterOrder();
        RecalcLayout();
        if (stats_bug_old()) {
            scroll_ = 0;   // 反臂：排序即回顶部
        } else {
            for (int i = 0; i < static_cast<int>(chapterOrder_.size()); ++i) {
                if (ChapterSpineAtRow(i) == anchorSpine) {
                    cursorChRow_ = i;
                    scroll_ = std::clamp(i * ChapterRowH(), 0, MaxScroll());
                    break;
                }
            }
        }
        hoverChRow_ = -1;
        invalidate();
    }

    void ScrollTo(int v)
    {
        v = std::clamp(v, 0, MaxScroll());
        if (v == scroll_) return;
        scroll_ = v;
        hoverRow_ = -1;
        hoverChRow_ = -1;
        invalidate();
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
            bc.c[i].width = widths[i];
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
            cc.c[i].width = widths[i];
            cx += widths[i];
        }
        cc.c[0].width = std::max(S(72), (x + W - fixed) - x - (fixed > 0 ? S(8) : 0));
        return cc;
    }

    // ---------------- 绘制辅助 ----------------
    int TextTop(draw::Canvas& cv, int cy, const widgets::Font& f)
    {
        return cy - cv.Measure(L"Ag", f).y / 2;
    }

    void DrawRight(draw::Canvas& cv, const std::wstring& s, int right, int cy,
                   const widgets::Font& f, const widgets::Color& c)
    {
        const int w = cv.Measure(s, f).x;
        cv.Text(s, right - w, TextTop(cv, cy, f), f, c);
    }

    void DrawSortCaret(draw::Canvas& cv, int cx, int cy, bool desc, const widgets::Color& c)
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

    void DrawLeftArrow(draw::Canvas& cv, int x, int cy, const widgets::Color& c)
    {
        const int w = S(5), h = S(4);
        cv.Line(x + w, cy - h, x, cy, c, 1.5);
        cv.Line(x, cy, x + w, cy + h, c, 1.5);
    }

    void DrawCard(draw::Canvas& cv, const widgets::Rect& r, const theme::ThemeTokens& t)
    {
        cv.Round(r, S(design_metrics::kRadius12), Col(t.status_bg));        // 卡片圆角 12（design-spec §3）
        cv.RoundStroke(r, S(design_metrics::kRadius12), Col(t.border), 1.0);
    }

    // hint = 区块口径（9.5pt、第三级灰、与标题同基线、不新增行）。
    // 统计页每个图都有一句「这个数是怎么来的」，否则读者只能猜。
    void DrawSectionTitle(draw::Canvas& cv, int x, int y, const std::string& label,
                          const theme::ThemeTokens& t, const std::string& hint = {})
    {
        // 区块标题 = h2 15/20 SemiBold，口径小字 = 11/16 ink3（design-spec §2）。
        // 去掉旧版标题前的圆点：它只是装饰，不承担分组（分组靠上面 24 的块距）。
        const widgets::Font lf = draw::FontPx(design_metrics::kFontSection, true);
        cv.Text(U8(label), x, y + S(2), lf, Col(t.text_primary));
        if (hint.empty()) return;
        const int hx = x + cv.Measure(U8(label), lf).x + S(12);
        const int avail = (x + ContentW()) - hx;
        if (avail <= S(48)) return;   // 放不下就整句不画，不画半句
        const widgets::Font hf = draw::FontPx(design_metrics::kFontMeta);
        cv.Text(draw::Ellipsize(cv, U8(hint), hf, avail), hx, y + S(6), hf,
                Col(t.text_muted));
    }

    // 空态：一句说明 + 一个主操作（ui-design-rules §5）。
    // 骨架与记录态同卡同高，不出现「只剩标题的空块」。按钮命中区记在 btnEmpty_。
    void DrawEmptyBlock(draw::Canvas& cv, const theme::ThemeTokens& t,
                        const std::string& title, const std::string& hint,
                        const std::string& action, int actId)
    {
        // 骨架与记录态一致：同一张满宽卡、同一高度（HeroH），只把内容换成说明 + 主操作。
        const int w = ContentW();
        const int h = HeroH();
        const widgets::Rect card(ContentX(), HeaderH() + NavStripH() + S(8) - scroll_, w, h);
        DrawCard(cv, card, t);
        const widgets::Font tf = draw::FontPx(design_metrics::kFontSection, true);
        const widgets::Font hf = draw::FontPx(design_metrics::kFontMeta);
        cv.Text(draw::Ellipsize(cv, U8(title), tf, w - S(48)), card.x + S(24), card.y + S(32),
                tf, Col(t.text_primary));
        cv.Text(draw::Ellipsize(cv, U8(hint), hf, w - S(48)), card.x + S(24), card.y + S(60),
                hf, Col(t.text_secondary));
        if (action.empty()) {
            btnEmpty_ = widgets::Rect();
            emptyAct_ = EmptyNone;
            return;
        }
        // 主按钮：高 36、水平内边距 20、圆角 18（design-spec §3；与错误页主按钮同尺寸）。
        const widgets::Font bf = draw::FontPx(design_metrics::kFontBody, true);
        const std::wstring lab = U8(action);
        const int lw = cv.Measure(lab, bf).x;
        const int bw = std::max(S(96), lw + S(40));
        const widgets::Rect btn(card.x + S(24), card.y + h - S(60), bw, S(36));
        cv.Round(btn, btn.height / 2.0, Col(t.accent));
        cv.Text(lab, btn.x + (bw - lw) / 2, btn.y + (S(36) - cv.Measure(lab, bf).y) / 2, bf,
                draw::OnAccent(t));
        btnEmpty_ = btn;
        emptyAct_ = actId;
    }

    // 范围为空 vs 从未记录：两种情况都不是「0」，也都不该显示 0。
    struct EmptySpec
    {
        std::string title;
        std::string hint;
        std::string action;
        int act = EmptyNone;
    };

    EmptySpec RangeEmptySpec() const
    {
        EmptySpec s;
        if (stats_.totalRows == 0) {
            s.title = Tr("stats.empty.title", "还没有阅读记录");
            s.hint = Tr("stats.empty.hint", "读几分钟再回来，这里会开始有数据。");
            s.action = Tr("stats.empty.open_action", "打开文件");
            s.act = EmptyOpenFile;
        } else {
            s.title = RangeLabel() + Tr("stats.empty.range_suffix", "没有阅读记录");
            s.hint = Tr("stats.empty.range_hint", "这段时间没有记录；换到「全部」可以看到更早的。");
            s.action = Tr("stats.range.all", "全部");
            s.act = EmptyAllRange;
        }
        return s;
    }

    void DrawRangeEmpty(draw::Canvas& cv, const theme::ThemeTokens& t)
    {
        const EmptySpec s = RangeEmptySpec();
        DrawEmptyBlock(cv, t, s.title, s.hint, s.action, s.act);
    }

    // 当前打开的书（「本书」作用域的来源）。出图钩子用 testBookPath_ 注入。
    std::string CurrentBookPath() const
    {
        if (!testBookPath_.empty()) return testBookPath_;
        auto& h = ui_portable::g_host;
        if (h.active && h.active->book && !h.active->homeActive)
            return h.active->book->get_book_path();
        return {};
    }

    // ---------------- 顶栏 / 侧栏 ----------------
    void DrawSidebar(draw::Canvas& cv, const widgets::Size& sz, const theme::ThemeTokens& t)
    {
        const int w = SidebarW();
        cv.Rect(widgets::Rect(0, 0, w, sz.y), Col(t.window_bg));
        cv.Line(w - 1, 0, w - 1, sz.y, Col(t.border), 1.0);

        // 字标：accent 竖条 + 文字（不使用应用图标，图标只出现在标题栏）。
        // 60 高的顶栏里放下来：字标 15/20 SemiBold（h2），副题 11/16 ink3。
        cv.Round(widgets::Rect(S(22), S(20), S(3), S(20)), S(3) / 2.0, Col(t.accent));
        cv.Text(L"SimpleReader", S(34), S(8), draw::FontPx(design_metrics::kFontSection, true), Col(t.text_primary));
        cv.Text(U8(Tr("stats.title", "阅读统计")), S(34), S(30), draw::FontPx(design_metrics::kFontMeta),
                Col(t.text_muted));

        for (int i = 0; i < kNavCount; ++i) {
            const widgets::Rect& r = navRects_[i];
            const bool sel = pageId_ == kNavOrder[i];
            const bool hot = (i == hoverNav_) && !sel;
            if (sel) {
                cv.Round(r, S(design_metrics::kRadius8), Col(t.hover_bg));
                cv.Round(widgets::Rect(r.x + S(3), r.y + S(9), S(2), r.height - S(18)), S(2) / 2.0, Col(t.accent));
            } else if (hot) {
                cv.Round(r, S(design_metrics::kRadius8), Col(t.hover_bg));
            }
            if (focusIdx_ == i) cv.RoundStroke(r, S(design_metrics::kRadius8), Col(t.focus_ring), design_metrics::kFocusRingWidth);
            const widgets::Font f = draw::FontPx(design_metrics::kFontBody);
            const widgets::Size m = cv.Measure(U8(Tr(kNavKeys[i], kNavDefs[i])), f);
            cv.Text(U8(Tr(kNavKeys[i], kNavDefs[i])), r.x + S(16), r.y + (r.height - m.y) / 2, f,
                    Col(sel ? t.text_primary : t.text_secondary));
        }
    }

    // 窄窗横排页签（左栏收起后的同一组导航）：当前项用 2 DIP 底条标记，
    // 与目录的「当前项竖条」同一个词表（2 宽 accent），只是方向跟着布局转。
    void DrawNavStrip(draw::Canvas& cv, const widgets::Size& sz, const theme::ThemeTokens& t)
    {
        cv.Rect(widgets::Rect(0, HeaderH(), sz.x, NavStripH()), Col(t.window_bg));
        const widgets::Font f = draw::FontPx(design_metrics::kFontBody);
        for (int i = 0; i < kNavCount; ++i) {
            const widgets::Rect& r = navRects_[i];
            const bool sel = pageId_ == kNavOrder[i];
            const bool hot = (i == hoverNav_) && !sel;
            if (hot) cv.Round(r, S(design_metrics::kRadius6), Col(t.hover_bg));
            if (focusIdx_ == i) cv.RoundStroke(r, S(design_metrics::kRadius6), Col(t.focus_ring), design_metrics::kFocusRingWidth);
            const std::wstring lab = U8(Tr(kNavKeys[i], kNavDefs[i]));
            const widgets::Size m = cv.Measure(lab, f);
            cv.Text(lab, r.x + (r.width - m.x) / 2, r.y + (r.height - m.y) / 2, f,
                    Col(sel ? t.text_primary : t.text_secondary));
            if (sel) {
                cv.Round(widgets::Rect(r.x + (r.width - S(16)) / 2, r.y + r.height - S(2), S(16), S(2)), S(2) / 2.0, Col(t.accent));
            }
        }
        cv.Line(0, HeaderH() + NavStripH() - 1, sz.x, HeaderH() + NavStripH() - 1, Col(t.border),
                1.0);
    }

    // 页脚：1 DIP hairline + 14 上距，一行 11/16 ink3。四屏（统计 / 关于 / 错误）同一口径。
    void DrawFooter(draw::Canvas& cv, const widgets::Size& sz, const theme::ThemeTokens& t)
    {
        const int lineY = sz.y - FooterH();
        const int x = ContentX();
        const int w = ContentW();
        cv.Line(x, lineY, x + w, lineY, Col(t.border), 1.0);
        const widgets::Font f = draw::FontPx(design_metrics::kFontMeta);
        const int ty = lineY + S(14);
        const std::wstring left = U8(RangeLabel());
        cv.Text(left, x, ty, f, Col(t.text_muted));
        const std::wstring right = U8(Tr("stats.footer.local", "记录只在本机"));
        const int rw = cv.Measure(right, f).x;
        if (x + w - rw > x + cv.Measure(left, f).x + S(24))
            cv.Text(right, x + w - rw, ty, f, Col(t.text_muted));
    }

    void DrawHeader(draw::Canvas& cv, widgets::Canvas& dc, const widgets::Size& sz, const theme::ThemeTokens& t)
    {
        const widgets::Font bf = draw::FontPx(design_metrics::kFontMeta);
        const int bh = S(30), by = (HeaderH() - S(30)) / 2;
        int right = sz.x - (Narrow() ? S(20) : S(24));

        // 范围切换：标题行右侧一行小控件（原来是左栏主导航的位置）。
        {
            static const char* const rk[3] = { "stats.range.week", "stats.range.month", "stats.range.all" };
            static const char* const rd[3] = { "近 7 天", "近 30 天", "全部" };
            const widgets::Font rf = draw::FontPx(design_metrics::kFontMeta);
            int rx = sz.x - (Narrow() ? S(20) : S(24));
            for (int k = 2; k >= 0; --k) {
                const std::wstring lab = U8(Tr(rk[k], rd[k]));
                const int wch = std::max(S(48), cv.Measure(lab, rf).x + S(20));
                rx -= wch;
                rangeRects_[k] = widgets::Rect(rx, by, wch, S(30));
                const bool on = range_ == k;
                if (on) cv.Round(rangeRects_[k], S(design_metrics::kRadius6), Col(t.hover_bg));
                cv.Text(lab, rangeRects_[k].x + (wch - cv.Measure(lab, rf).x) / 2,
                        rangeRects_[k].y + (S(30) - cv.Measure(lab, rf).y) / 2, rf,
                        Col(on ? t.text_primary : t.text_muted));
                rx -= S(4);
            }
            right = rx;   // 导出按钮从芯片左侧往左排
        }

        const std::wstring mdLabel = U8(Tr("stats.export.md", "导出 Markdown"));
        const std::wstring csvLabel = U8(Tr("stats.export.csv", "导出 CSV"));
        const std::wstring backLabel = U8(Tr("stats.nav.books", "书目"));

        // 窄窗先收次级 chrome（design-spec §10 第 2 条）：导出按钮整组不画、命中区清空。
        if (Narrow()) {
            btnMd_ = widgets::Rect();
            btnCsv_ = widgets::Rect();
            right = sz.x - S(20);
        } else {
            btnMd_ = widgets::Rect(right - std::max(S(64), cv.Measure(mdLabel, bf).x + S(24)), by,
                            std::max(S(64), cv.Measure(mdLabel, bf).x + S(24)), bh);
            right = btnMd_.x - S(8);
            btnCsv_ = widgets::Rect(right - std::max(S(62), cv.Measure(csvLabel, bf).x + S(24)), by,
                             std::max(S(62), cv.Measure(csvLabel, bf).x + S(24)), bh);
            right = btnCsv_.x - S(8);
        }
        if (pageId_ == kChapters) {
            const int bw = cv.Measure(backLabel, bf).x + S(40);
            btnBack_ = widgets::Rect(right - bw, by, bw, bh);
            right = btnBack_.x - S(8);
        } else {
            btnBack_ = widgets::Rect();
        }

        std::wstring title;
        std::wstring sub;
        if (pageId_ == kChapters && selectedBook_ >= 0 &&
            selectedBook_ < static_cast<int>(stats_.meta.books.size())) {
            const stats_model::BookStat& b = stats_.meta.books[static_cast<std::size_t>(selectedBook_)];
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
            addMeta(ui_portable::stats_fmt_relative(b.lastOpenUs, today_day_num()));
            sub = meta.empty() ? U8(Tr("stats.chapters.select_hint", "在书目页选择一本书查看章节"))
                               : U8(meta);
        } else {
            switch (pageId_) {
            case kOverview:
                title = U8(Tr("stats.nav.overview", "概览"));
                // design-spec §6：标题区 = h1 + 一句话口径说明（11/16 ink3）。
                sub = U8(Tr("stats.caption", "时长只计阅读停留，不含排版与首次解码"));
                break;
            case kBooks:
                title = U8(Tr("stats.nav.books", "书目"));
                sub = U8(RangeLabel());
                break;
            case kRhythm:
                title = U8(Tr("stats.nav.rhythm", "阅读节律"));
                sub = U8(RangeLabel());
                break;
            case kChapters:
            default:
                title = U8(Tr("stats.nav.chapters", "章节"));
                sub = U8(Tr("stats.chapters.select_hint", "在书目页选择一本书查看章节"));
                break;
            }
        }

        const int btnLeft = btnBack_.empty() ? (btnCsv_.empty() ? right : btnCsv_.x) : btnBack_.x;
        const int maxW = std::max(S(80), btnLeft - S(16) - ContentX());
        const widgets::Font tf = draw::FontPx(design_metrics::kFontTitle, true);    // h1 20/28
        const widgets::Font sf = draw::FontPx(design_metrics::kFontMeta);        // 口径说明 11/16 ink3
        // 面包屑「书目 › 书名」：前缀与「‹书目」按钮是同一个落点（D7 的第二个入口）。
        crumbRect_ = widgets::Rect();
        int titleX = ContentX();
        int crumbW = 0;
        if (pageId_ == kChapters && selectedBook_ >= 0) {
            const std::wstring crumb = U8(Tr("stats.nav.books", "书目")) + U8(" \u203A ");
            crumbW = cv.Measure(crumb, tf).x;
            cv.Text(crumb, ContentX(), S(8), tf, Col(t.accent));
            crumbRect_ = widgets::Rect(ContentX(), 0, crumbW, HeaderH());
            titleX = ContentX() + crumbW;
        }
        cv.Text(draw::Ellipsize(cv, title, tf, std::max(S(60), maxW - crumbW)), titleX, S(8), tf,
                Col(t.text_primary));
        cv.Text(draw::Ellipsize(cv, sub, sf, maxW), ContentX(), S(36), sf, Col(t.text_muted));
        cv.Line(SidebarW(), HeaderH() - 1, sz.x, HeaderH() - 1, Col(t.border), 1.0);

        auto drawBtn = [&](const widgets::Rect& r, int id, const std::wstring& label, bool arrow) {
            if (r.empty()) return;
            const bool hot = hoverBtn_ == id;
            cv.Round(r, r.height / 2.0, Col(hot ? t.hover_bg : t.window_bg));
            cv.RoundStroke(r, r.height / 2.0, Col(hot ? t.rule_strong : t.border), 1.0);
            const int cy = r.y + r.height / 2;
            const widgets::Color fg = Col(hot ? t.text_primary : t.text_secondary);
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

    void DrawTableHeader(draw::Canvas& cv, const widgets::Size& sz, const theme::ThemeTokens& t)
    {
        const int y = HeaderH();
        const int h = TableHeaderH();
        cv.Rect(widgets::Rect(SidebarW(), y, sz.x - SidebarW(), h), Col(t.window_bg));
        cv.Line(ContentX(), y + h - 1, ContentX() + ContentW(), y + h - 1, Col(t.border), 1.0);

        const widgets::Font hf = draw::FontPx(design_metrics::kFontMeta, false);
        const int cy = y + h / 2;

        if (pageId_ == kChapters) {
            chCols_ = ComputeChCols();
            const ChCols& cc = chCols_;
            auto cell = [&](const std::wstring& label, int x, int w, int colId, bool rightAlign) {
                const bool active = chSortCol_ == colId;
                const bool hot = hoverSortCol_ == colId;
                const widgets::Font f = draw::FontPx(design_metrics::kFontMeta, active);
                const widgets::Color c = Col(active ? t.text_primary : (hot ? t.accent : t.text_secondary));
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
            if (cc.c[1].shown) cell(U8(Tr("stats.chapter.col.dur", "阅读时长")), cc.c[1].x, cc.c[1].width, 1, true);
            if (cc.c[2].shown)
                cell(U8(Tr("stats.chapter.col.pct", "占全书")), cc.c[2].x, cc.c[2].width, 2, true);
            if (cc.c[3].shown) cell(U8(Tr("stats.chapter.col.frag", "会话段数")), cc.c[3].x, cc.c[3].width, 3, true);
        }
    }

    // ---------------- 概览 ----------------
    // 行焦点环：与目录同一套几何（2 DIP 厚 + 外扩 1 DIP、focus_ring token、0 ms 硬切、
    // 环先画字后画）。书目行与章节行共用这一份，不写第二份。
    void DrawRowFocusRing(draw::Canvas& cv, const widgets::Rect& rr, int radius,
                          const theme::ThemeTokens& t) const
    {
        draw::FocusRing ring;
        ring.color = Col(t.focus_ring);
        ring.width = 2.0;
        ring.insetLeft = ring.insetTop = S(1);
        // 宽度原来写的是 S(2)（与 2*S(1) 在 125%/150% 缩放下差 1 px），右扩量补齐差值。
        ring.insetRight = S(2) - S(1);
        ring.insetBottom = 0;
        ring.radius = radius + S(1);
        draw::DrawFocusRing(cv.canvas(), rr, ring);
    }

    void DrawBar(draw::Canvas& cv, int cx, int baseline, int bw, int h, const widgets::Color& fill)
    {
        if (h <= 0) return;
        const double rad = std::min<double>(S(3), std::max(0.0, h / 2.0));
        cv.Round(widgets::Rect(cx - bw / 2, baseline - h, bw, h), rad, fill);
    }

    // ---------------- 书目 ----------------
    // ---------------- 章节 ----------------
    // ---------------- 概览（方案 A：单列滚动） ----------------
    int today_day_num() const
    {
        return static_cast<int>(stats_.meta.day7Num[6]);
    }

    int range_page_for_days() const
    {
        if (days_ == 7) return kRange7;
        if (days_ == 30) return kRange30;
        return kRangeAll;
    }

    std::string RangeLabel() const
    {
        if (days_ == 7) return Tr("stats.range.week", "近 7 天");
        if (days_ == 30) return Tr("stats.range.month", "近 30 天");
        return Tr("stats.range.all", "全部");
    }

    std::string DurUs(int64_t us) const
    {
        return ui_portable::stats_fmt_duration(us / 1000000);
    }

    std::string MaybeDur(const readstats::Maybe<int64_t>& m) const
    {
        return m.is_known() ? DurUs(m.value) : std::string("\u2014");
    }

    // 书名表：ApplyLoaded 时建一次 path->title（O(B)），绘制期只查哈希。
    // 旧实现每帧每行线性扫全库（N=2000 时每帧 1.6 万次字符串比较）。
    void BuildTitleMap()
    {
        titleByPath_.clear();
        for (const auto& b : stats_.meta.books) {
            if (b.title.empty()) continue;
            titleByPath_.emplace(b.path, b.title);   // 首个非空书名赢（与旧线性扫一致）
        }
        titleMapEpoch_ = stats_.meta.books.size();
    }

    std::string BookTitle(const std::string& key) const
    {
        ++titleLookups_;
        // 表命中即返回；未命中走路径末段兜底（不再线性扫全库 ⇒ 全库比较次数恒 0）。
        const auto it = titleByPath_.find(key);
        if (it != titleByPath_.end()) return it->second;
        ++titleMapMisses_;
        const std::size_t slash = key.find_last_of("/\\");
        return slash == std::string::npos ? key : key.substr(slash + 1);
    }

    // 0 = 周一 … 6 = 周日。epoch day 0（1970-01-01）是周四，故 +3。
    static int weekday_index(int64_t day_num)
    {
        return static_cast<int>(((day_num % 7) + 7 + 3) % 7);
    }

    // 本地日 → "MM-DD"（加 12 小时再取本地时间，正负时区都不会跨日）。
    static std::string month_day_of(int64_t day_num)
    {
        const std::time_t t = static_cast<std::time_t>(day_num * 86400LL + 43200LL);
        std::tm lt{};
#if defined(_WIN32)
        if (localtime_s(&lt, &t) != 0) return {};
#else
        if (localtime_r(&t, &lt) == nullptr) return {};
#endif
        char buf[16]{};
        std::snprintf(buf, sizeof(buf), "%02d-%02d", lt.tm_mon + 1, lt.tm_mday);
        return buf;
    }

    // 列 = 星期几（一..日），行 = 周。十年数据不可能整块画出来，最多给最近半年。
    int HeatRows() const
    {
        const int days = static_cast<int>(stats_.heat.days.size());
        return std::min(26, std::max(1, (days + 6) / 7));
    }

    bool heat_truncated() const
    {
        return static_cast<int>(stats_.heat.days.size()) > HeatRows() * 7;
    }

    int HeatCell() const
    {
        const int avail = ContentW() - S(8);
        const int gap = S(3);
        return std::max(S(6), std::min(S(22), (avail - 6 * gap) / 7));
    }

    int CalH() const { return S(18) + HeatRows() * (HeatCell() + S(3)); }

    int PerBookRows() const
    {
        const int n = static_cast<int>(stats_.perBook.books.size());   // 全量行（438 本也滚得到底）
        return stats_bug_old() ? std::min(8, n) : n;                   // 反臂：只给前 8 行
    }

    // 书目页第一行顶（内容坐标，未减 scroll_）：标题区 → 段标题 → 列头 24。
    int BooksFirstRowY() const
    {
        return HeaderH() + NavStripH() + S(8) + SecTitleH() + TableHeaderH();
    }
    int BookRowTop(int i) const { return BooksFirstRowY() + i * BookRowH() - scroll_; }
    int BookFirstVisibleRow() const
    {
        const int rel = scroll_ - (BooksFirstRowY() - ContentTop());
        if (rel <= 0) return 0;
        return std::min(std::max(0, PerBookRows() - 1), rel / BookRowH());
    }
    // 视口最后一行（与 DrawChapters 的 last 同一套：多留一行防半行）。
    int BookLastVisibleRow() const
    {
        const int rel = scroll_ - (BooksFirstRowY() - ContentTop());
        const int last = (rel + ViewH()) / BookRowH() + 1;
        return std::min(std::max(0, PerBookRows() - 1), last);
    }
    int BooksH() const { return PerBookRows() * BookRowH(); }

    // 整页高度：与各页 Draw* 的推进顺序逐项对应（滚动范围靠它）。
    // KPI 网格的列/行/卡高：概览页排版与整页高度必须用同一组数，否则滚动范围对不上。
    bool KpiNarrow() const { return ContentW() < S(560); }
    int KpiCount() const { return 8; }
    int KpiCols() const { return KpiNarrow() ? 1 : 3; }
    int KpiGap() const { return KpiNarrow() ? S(10) : S(16); }
    int KpiCardH() const { return KpiNarrow() ? S(64) : S(92); }
    int KpiRows() const { return (KpiCount() + KpiCols() - 1) / KpiCols(); }
    int KpiBlockH() const { return KpiRows() * KpiCardH() + (KpiRows() - 1) * KpiGap(); }

    int OverviewHeight() const
    {
        const int notice = stats_.dbRecovered ? S(42) : 0;
        return notice + S(8) + HeroH() + S(14) + KpiBlockH() + S(24) + (SecTitleH() + CalH()) +
               S(24) + (SecTitleH() + S(132)) + S(28);
    }

    // 完成情况块的行数：窄窗 2×2，宽窗 1×4（与绘制处同一组判据）。
    int CompletionRows() const { return KpiNarrow() ? 2 : 1; }
    int CompletionBlockH() const
    {
        return CompletionRows() * S(92) + (CompletionRows() - 1) * S(10);
    }

    int BooksPageHeight() const
    {
        return S(8) + (SecTitleH() + TableHeaderH() + BooksH()) + S(24) +
               (SecTitleH() + CompletionBlockH()) + S(28);
    }

    int RhythmPageHeight() const
    {
        return S(8) + (SecTitleH() + S(132)) + S(28);
    }

    // 数字一律走等宽字面：整数右对齐、小数点固定在同一竖线、单位小一号弱色。
    widgets::Font MonoFont(double px, bool bold) const
    {
        widgets::Font f = draw::FontPx(px, bold);
        f.face = L"Consolas";   // 本机必有；无则退回默认字面（仍比两端对齐准）
        return f;
    }

    // xPoint = 小数点所在的竖线；整数向左展开、小数向右展开、单位跟在小数之后。
    void DrawNumber(draw::Canvas& cv, const statnum::Parts& p, int xPoint, int yTop,
                    const widgets::Font& f, const widgets::Font& uf, const widgets::Color& main,
                    const widgets::Color& weak)
    {
        if (!p.has_value) {
            const std::wstring dash = U8("\u2014");
            cv.Text(dash, xPoint - cv.Measure(dash, f).x, yTop, f, weak);
            return;
        }
        const std::wstring ip = U8(p.integer);
        cv.Text(ip, xPoint - cv.Measure(ip, f).x, yTop, f, main);
        int x = xPoint;
        if (!p.fraction.empty()) {
            const std::wstring fr = U8("." + p.fraction);
            cv.Text(fr, x, yTop, f, main);
            x += cv.Measure(fr, f).x;
        }
        if (!p.unit.empty()) {
            cv.Text(U8(" " + p.unit), x + S(3), yTop + S(3), uf, weak);
        }
    }

    // 一列数字的整数宽度（像素）：同一列的整数都右对齐到这条线，小数点自然共线。
    int IntFieldPx(draw::Canvas& cv, const std::vector<statnum::Parts>& column,
                   const widgets::Font& f) const
    {
        return statnum::integer_field_width(column) * cv.Measure(L"0", f).x;
    }

    // KPI 卡（design-spec §6）：宽窗 3 等分、padding 20/24、标签 11/16 ink3 + 数值 24/32；
    // 窄窗竖排单列、卡片高 64、内边距 16、标签与数值同行（左标签 / 右数值）。
    // 「值大标小」：标签永远比数值更小更淡。
    void DrawKpiCard(draw::Canvas& cv, const widgets::Rect& r, const std::string& label,
                     const statnum::Parts& value, int intFieldPx, const theme::ThemeTokens& t,
                     bool narrow)
    {
        DrawCard(cv, r, t);
        const widgets::Font lf = draw::FontPx(design_metrics::kFontMeta);          // 11/16
        if (narrow) {
            const widgets::Font vf = MonoFont(design_metrics::kFontTitle, true);     // 20/28
            const widgets::Size lm = cv.Measure(U8(label), lf);
            cv.Text(U8(label), r.x + S(16), r.y + (r.height - lm.y) / 2, lf, Col(t.text_muted));
            // 右对齐：单位宽 + 整数域宽从右边倒推小数点竖线。
            const int unitW = value.unit.empty() ? 0 : cv.Measure(U8(" " + value.unit), MonoFont(design_metrics::kFontControl, false)).x + S(3);
            const int xPoint = r.x + r.width - S(16) - unitW - intFieldPx;
            DrawNumber(cv, value, xPoint, r.y + (r.height - cv.Measure(L"0", vf).y) / 2,
                       vf, MonoFont(design_metrics::kFontControl, false), Col(t.text_primary), Col(t.text_muted));
            return;
        }
        cv.Text(U8(label), r.x + S(24), r.y + S(20), lf, Col(t.text_muted));
        const widgets::Font vf = MonoFont(design_metrics::kFontDisplay, true);         // 24/32
        DrawNumber(cv, value, r.x + S(24) + intFieldPx, r.y + S(44), vf, MonoFont(design_metrics::kFontControl, false),
                   Col(t.text_primary), Col(t.text_secondary));
    }

    void DrawOverview(draw::Canvas& cv, const theme::ThemeTokens& t)
    {
        bookRows_.clear();
        const int x = ContentX();
        const int w = ContentW();
        int y = HeaderH() + NavStripH() + S(8) - scroll_;
        const readstats::Summary& sm = stats_.summary;

        if (stats_.empty) {
            DrawRangeEmpty(cv, t);
            return;
        }

        // 0) S1：坏库归档说明常驻一行（本次启动真的发生过才显示）。
        if (stats_.dbRecovered) {
            const widgets::Font nf = draw::FontPx(design_metrics::kFontMeta);
            // 键与「显示与否」都由数据层给（stats_page::db_recovery_hint_key），
            // UI 不再各写一遍；键为空串表示这一行不该画。
            const std::string hintKey = stats_page::db_recovery_hint_key(stats_.dbRecoveryMode);
            std::string line;
            if (stats_.dbRecoveryMode == 2) {
                // 改名失败：原库没动、本次不记录——不要写「已留档」骗用户。
                line = Tr(hintKey.c_str(),
                    "阅读记录库暂时不可用（原文件未被改动），本次阅读不会被记录。");
            } else {
                // 译文作数据、字面 %s 作格式：避免译文里的 % 读野参数（CWE-134）。
                line = Tr(hintKey.c_str(),
                    "阅读记录库已损坏，已留档为 %s，新记录从这里开始。");
                const std::size_t pos = line.find("%s");
                if (pos != std::string::npos) line.replace(pos, 2, stats_.dbArchiveName);
            }
            const widgets::Rect box(x, y, w, S(30));
            cv.Round(box, S(design_metrics::kRadius8), Col(t.hover_bg));
            cv.Text(draw::Ellipsize(cv, U8(line), nf, w - S(24)), x + S(12), y + S(8), nf,
                    Col(t.text_secondary));
            y += S(30) + S(12);
        }

        // 1) 主卡：总时长 + 右侧 2x2（今日 / 近 7 天 / 近 30 天 / 日均）。
        const widgets::Rect hero(x, y, w, HeroH());
        DrawCard(cv, hero, t);
        cv.Round(widgets::Rect(hero.x, hero.y + S(14), S(3), hero.height - S(28)), S(3) / 2.0, ChartInk(t, 0.45));

        const int leftX = hero.x + S(24);
        const int leftW = std::max(S(140), static_cast<int>(w * 0.44) - S(28));
        cv.Text(U8(Tr("stats.overview.total", "总阅读时长")), leftX, hero.y + S(20),
                draw::FontPx(design_metrics::kFontMeta), Col(t.text_muted));
        const statnum::Parts totalPart = statnum::format_duration_kpi(sm.total_us);
        // 主数值是本屏唯一锚点：display-wide 30（design-spec §2），其余一律比它小。
        const widgets::Font bigF = MonoFont(design_metrics::kFontHero, true);
        DrawNumber(cv, totalPart, leftX + IntFieldPx(cv, { totalPart }, bigF), hero.y + S(40),
                   bigF, MonoFont(design_metrics::kFontBody, false), Col(t.text_primary), Col(t.text_secondary));
        const std::string heroSub =
            Tr("stats.overview.streak", "连续阅读") + " " + std::to_string(sm.current_streak) +
            Tr("stats.summary.streak_unit", " 天") + " · " +
            Tr("stats.overview.active", "活跃") + " " + std::to_string(sm.active_days) +
            Tr("stats.day_unit", " 天") + " · " + RangeLabel();
        cv.Text(draw::Ellipsize(cv, U8(heroSub), draw::FontPx(design_metrics::kFontMeta), leftW), leftX,
                hero.y + S(92), draw::FontPx(design_metrics::kFontMeta), Col(t.text_muted));

        // 作用域对照：本书（当前打开的那本，范围内累计）与今日（全部书目）。
        // 两个数口径不同，标签必须写出来；没有打开书时「本书」整段不画——
        // 写 0 会被读成「今天这本书没读」。
        {
            std::string scope;
            const std::string curBook = CurrentBookPath();
            if (!curBook.empty()) {
                for (const auto& b : stats_.perBook.books) {
                    if (b.book_key != curBook) continue;
                    scope = Tr("stats.scope.book", "本书") + " " +
                            ui_portable::stats_fmt_short(
                                static_cast<double>(b.us) / 1000000.0);
                    break;
                }
            }
            const std::string today = Tr("stats.overview.today", "今日") + " " +
                ui_portable::stats_fmt_short(static_cast<double>(sm.today_us) / 1000000.0);
            if (!scope.empty()) scope += Tr("stats.scope.sep", " · ");
            scope += today;
            cv.Text(draw::Ellipsize(cv, U8(scope), draw::FontPx(design_metrics::kFontMeta), leftW), leftX,
                    hero.y + S(116), draw::FontPx(design_metrics::kFontMeta), Col(t.text_muted));
        }

        const int panelX = hero.x + static_cast<int>(w * 0.50);
        const int panelW = hero.x + w - S(18) - panelX;
        if (panelW > S(180)) {
            cv.Line(panelX - S(8), hero.y + S(20), panelX - S(8), hero.y + hero.height - S(20),
                    Col(t.border), 1.0);
            const int midY = hero.y + hero.height / 2;
            cv.Line(panelX + S(8), midY, hero.x + w - S(20), midY, Col(t.border), 1.0);
            const int cellW = panelW / 2;
            const statnum::Parts vals[4] = {
                statnum::format_duration(sm.today_us), statnum::format_duration(sm.last7_us),
                statnum::format_duration(sm.last30_us),
                sm.day_avg_us.is_known() ? statnum::format_duration_kpi(sm.day_avg_us.value)
                                         : statnum::missing(),
            };
            const widgets::Font cellF = MonoFont(design_metrics::kFontSection, true);
            // 两列各自求整数宽度：同列的今日/近 30 天小数点才能对上。
            const std::vector<statnum::Parts> col0{ vals[0], vals[2] };
            const std::vector<statnum::Parts> col1{ vals[1], vals[3] };
            const int cellField[2] = { IntFieldPx(cv, col0, cellF), IntFieldPx(cv, col1, cellF) };
            // 口径已是滚动窗口（近 7 天 / 近 30 天），文案沿用集成线既有键；
            // 第 4 列保留「日均」（列宽对齐由上面 IntFieldPx 保证）。
            const char* labKeys[4] = { "stats.overview.today", "stats.range.week",
                                       "stats.range.month", "stats.overview.day_avg" };
            const char* labDefs[4] = { "今日", "近 7 天", "近 30 天", "日均" };
            for (int i = 0; i < 4; ++i) {
                const int cx = panelX + (i % 2) * cellW;
                const int cy = hero.y + (i / 2) * (hero.height / 2);
                cv.Text(U8(Tr(labKeys[i], labDefs[i])), cx + S(8), cy + S(16), draw::FontPx(design_metrics::kFontMeta),
                        Col(t.text_muted));
                DrawNumber(cv, vals[i], cx + S(8) + cellField[i % 2], cy + S(34), cellF,
                           MonoFont(design_metrics::kFontMeta, false), Col(t.text_primary), Col(t.text_secondary));
            }
        }

        // 2) KPI 8 项（design-spec §6：宽窗 3 等分卡，间距 16；<560 竖排单列，间距 10）。
        // 8 项一个不删：3 列排成 3/3/2，末行右侧空位不补占位块。
        y += HeroH() + S(14);
        const bool kpiNarrow = KpiNarrow();
        const int kpiColsN = KpiCols();
        const int gap = KpiGap();
        const int kw = (w - gap * (kpiColsN - 1)) / kpiColsN;
        const int kh = KpiCardH();
        auto count_part = [](int64_t n, const char* unit) {
            statnum::Parts p;
            p.has_value = true;
            p.integer = std::to_string(n);
            p.unit = unit;
            return p;
        };
        const statnum::Parts kpiVals[8] = {
            count_part(sm.active_days, Tr("stats.day_unit", "天").c_str()),
            sm.longest_session_us.is_known() ? statnum::format_duration(sm.longest_session_us.value)
                                             : statnum::missing(),
            sm.avg_session_us.is_known() ? statnum::format_duration(sm.avg_session_us.value)
                                         : statnum::missing(),
            sm.median_session_us.is_known() ? statnum::format_duration(sm.median_session_us.value)
                                            : statnum::missing(),
            // 第 5 格原为「日均」，与右侧 2x2 的日均同一个数，同一屏出现两次；
            // 换成会话段数（按 30 分钟间隔切分），补一个 2x2 里没有的量。
            count_part(static_cast<int64_t>(sm.sessions.size()),
                       Tr("stats.unit.times", "次").c_str()),
            sm.best_day_us.is_known() ? statnum::format_duration_kpi(sm.best_day_us.value)
                                      : statnum::missing(),
            count_part(stats_.meta.bookCount, Tr("home.unit.books", "本").c_str()),
            stats_.speedCpm.is_known()
                ? statnum::format_speed(stats_.speedCpm.value, Tr("stats.unit.cpm", "字/分").c_str())
                : statnum::missing(),
        };
        // 非「有值」的指标用一句话替代数字：样本不足 ≠ 0，也不等于「不适用」。
        std::string kpiNotes[8];
        if (stats_.speedCpm.is_unknown()) kpiNotes[7] = Tr("stats.kpi.speed_low", "样本不足");
        std::vector<statnum::Parts> kpiCols[3];
        for (int i = 0; i < 8; ++i) kpiCols[i % kpiColsN].push_back(kpiVals[i]);
        int kpiField[3] = { 0, 0, 0 };
        const widgets::Font kpiVf = MonoFont(kpiNarrow ? design_metrics::kFontTitle : design_metrics::kFontDisplay, true);
        for (int c = 0; c < kpiColsN; ++c) kpiField[c] = IntFieldPx(cv, kpiCols[c], kpiVf);
        const char* kpiKeys[8] = {
            "stats.kpi.active_days", "stats.kpi.longest_session", "stats.kpi.avg_session",
            "stats.kpi.median_session", "stats.kpi.sessions", "stats.kpi.best_day",
            "stats.kpi.books", "stats.kpi.speed" };
        const char* kpiDefs[8] = { "活跃天数", "最长单次", "平均单次", "中位单次",
                                   "会话数", "最佳单日", "累计书目", "读速" };
        for (int i = 0; i < 8; ++i) {
            const widgets::Rect r(x + (i % kpiColsN) * (kw + gap), y + (i / kpiColsN) * (kh + gap), kw, kh);
            if (!kpiNotes[i].empty()) {
                // 样本不足：整卡换成一句「样本不足」，与有值卡同骨架同高（不留空数字位）。
                DrawCard(cv, r, t);
                const widgets::Font nf = MonoFont(design_metrics::kFontControl, false);
                cv.Text(U8(Tr(kpiKeys[i], kpiDefs[i])),
                        r.x + (kpiNarrow ? S(16) : S(24)),
                        r.y + (kpiNarrow ? S(16) : S(20)), draw::FontPx(design_metrics::kFontMeta), Col(t.text_muted));
                cv.Text(draw::Ellipsize(cv, U8(kpiNotes[i]), nf, r.width - S(32)),
                        r.x + (kpiNarrow ? S(16) : S(24)),
                        r.y + (kpiNarrow ? S(36) : S(44)), nf, Col(t.text_secondary));
                continue;
            }
            DrawKpiCard(cv, r, Tr(kpiKeys[i], kpiDefs[i]), kpiVals[i], kpiField[i % kpiColsN], t,
                        kpiNarrow);
        }
        y += KpiBlockH() + S(24);

        // 3) 日历热力图（范围内连续每天，含 0 值）。
        {
            std::string calTitle = Tr("stats.calendar.title", "阅读日历");
            if (heat_truncated()) calTitle += Tr("stats.calendar.recent", "（最近半年）");
            DrawSectionTitle(cv, x, y, calTitle, t,
                             Tr("stats.hint.calendar", "每格一天，越深读得越久"));
            const std::string hovered = hoverCal_ >= 0
                ? calHint_.empty() ? std::string() : calHint_
                : std::string();
            if (!hovered.empty()) {
                DrawRight(cv, U8(hovered), x + w, y + S(14), draw::FontPx(design_metrics::kFontMeta),
                          Col(t.text_primary));
            }
        }
        y += SecTitleH();
        {
            const int cell = HeatCell();
            const int gapCell = S(3);
            const int64_t maxUs = std::max<int64_t>(1, stats_.heat.max_us);
            const auto& days = stats_.heat.days;
            const widgets::Font wf = draw::FontPx(design_metrics::kFontMeta);
            const char* const names[7] = { "一", "二", "三", "四", "五", "六", "日" };
            for (int i = 0; i < 7; ++i) {
                const std::wstring label = U8(names[i]);
                const int lw = cv.Measure(label, wf).x;
                cv.Text(label, x + i * (cell + gapCell) + (cell - lw) / 2, y + S(2), wf,
                        Col(t.text_secondary));
            }
            calCells_.clear();
            const int rows = HeatRows();
            const int cap = rows * 7;
            const int begin = std::max(0, static_cast<int>(days.size()) - cap);
            const int lead = begin < static_cast<int>(days.size())
                                 ? weekday_index(days[static_cast<std::size_t>(begin)].day_num)
                                 : 0;
            const int top = y + S(18);
            for (int i = begin; i < static_cast<int>(days.size()); ++i) {
                const int slot = lead + (i - begin);
                const int col = slot % 7;
                const int row = slot / 7;
                if (row >= rows) break;
                const widgets::Rect cr(x + col * (cell + gapCell), top + row * (cell + gapCell), cell,
                                cell);
                widgets::Color fill = Col(t.track_bg);
                const int step = ChartStepOf(days[static_cast<std::size_t>(i)].us, maxUs);
                if (step >= 0) fill = ChartStep(t, step);
                cv.Round(cr, S(design_metrics::kRadius3), fill);
                if (static_cast<int>(calCells_.size()) == hoverCal_) {
                    cv.RoundStroke(cr, S(design_metrics::kRadius3), Col(t.text_primary), 1.5);
                }
                calCells_.push_back(cr);
                calDays_.push_back(days[static_cast<std::size_t>(i)]);
            }
        }
        y += CalH() + S(24);

        // 4) 时段分布（跨小时按时长占比摊分）。
        DrawSectionTitle(cv, x, y, Tr("stats.hours.title", "时段分布"), t,
                         Tr("stats.hint.hours", "按会话时长摊到所跨小时，单位分钟"));
        y += SecTitleH();
        {
            const int h = S(116);
            int64_t maxUs = 1;
            for (int64_t v : stats_.hours.us) maxUs = std::max(maxUs, v);
            const int bw = std::max(S(4), (w - 23 * S(4)) / 24);
            hourBars_.clear();
            if (hoverHour_ >= 0) {
                char hb[64]{};
                std::snprintf(hb, sizeof(hb), "%02d:00 \u2014 %s", hoverHour_,
                              ui_portable::stats_fmt_duration(
                                  stats_.hours.us[std::clamp(hoverHour_, 0, 23)] / 1000000).c_str());
                DrawRight(cv, U8(hb), x + w, y - SecTitleH() + S(14), draw::FontPx(design_metrics::kFontMeta),
                          Col(t.text_primary));
            }
            const widgets::Font lf = draw::FontPx(design_metrics::kFontMeta);   // 柱顶标 11 号
            // 柱顶数值按柱距抽稀（stride = ceil(标签宽 / 柱距)）：窄窗永不整排消失，
            // 相邻标签中心距 ≥ 标签宽 ⇒ 互不相交。
            const int barPitch = bw + S(4);
            const int labelW = cv.Measure(L"00", lf).x + S(6);
            const int labelStride =
                std::max(1, (labelW + barPitch - 1) / std::max(1, barPitch));
            for (int i = 0; i < 24; ++i) {
                const int bh = static_cast<int>(stats_.hours.us[i] * h / maxUs);
                const int bx = x + i * (bw + S(4));
                const int step = ChartStepOf(stats_.hours.us[i], maxUs);
                const widgets::Rect bar(bx, y + h - std::max(S(2), bh), bw, std::max(S(2), bh));
                cv.Round(bar, S(design_metrics::kRadius3), step >= 0 ? ChartStep(t, step) : Col(t.track_bg));
                // 柱顶圆角 3、柱底贴基线保持方角：底部 3 px 补一刀方角。
                if (bar.height > S(3))
                    cv.Rect(widgets::Rect(bar.x, bar.y + bar.height - S(3), bar.width, S(3)),
                            step >= 0 ? ChartStep(t, step) : Col(t.track_bg));
                if (step >= 0 &&
                    (stats_bug_old() ? bw >= S(28) : (i % labelStride) == 0)) {
                    const std::wstring lab = U8(std::to_string(
                        static_cast<int>((stats_.hours.us[i] + 30000000) / 60000000)));
                    const int lw = cv.Measure(lab, lf).x;
                    cv.Text(lab, bx + (bw - lw) / 2, bar.y - S(16), lf, Col(t.text_muted));
                }
                if (i % 6 == 0) {
                    cv.Text(U8(std::to_string(i)), bx, y + h + S(4), lf, Col(t.text_muted));
                }
                hourBars_.push_back(widgets::Rect(bx, y, bw + S(4), h + S(20)));
            }
        }
        y += S(132) + S(24);
    }

    // 书目页：单册时长（占比 = 占总时长）+ 完成情况。沿用旧版的卡片与行高节奏。
    void DrawBooksPage(draw::Canvas& cv, const theme::ThemeTokens& t)
    {
        // 命中表按帧重建：不 clear 会跨帧累积（每帧 +8 个矩形 ⇒ 内存单调涨，且命中停在旧滚动位）。
        if (!stats_bug_old()) bookRows_.clear();
        int x = ContentX();
        int w = ContentW();
        int y = HeaderH() + NavStripH() + S(8) - scroll_;
        if (stats_.empty) {
            DrawRangeEmpty(cv, t);
            return;
        }
        // 6) 单册（占比 = 占总时长；点一行下钻到章节）。
        DrawSectionTitle(cv, x, y, Tr("stats.book.title2", "单册时长"), t,
                         Tr("stats.hint.books", "占比 = 占该范围总时长"));
        y += SecTitleH();
        {
            // 列名与下面各行的数值右边界对齐：两个数不再是无标签的裸数字。
            // 同时是可点的排序入口（与章节页表头同一套：点一次降序、再点升序）。
            const widgets::Font hf = draw::FontPx(design_metrics::kFontMeta);
            auto hdr = [&](const std::wstring& label, int anchorX, bool leftAlign, int slot, int col) {
                const bool active = sortCol_ == col;
                const int tw = cv.Measure(label, hf).x;
                const int tx = leftAlign ? anchorX : anchorX - tw;
                cv.Text(label, tx, leftAlign ? y : y + S(6), hf,
                        Col(active ? t.text_primary : t.text_secondary));
                if (active)
                    DrawSortCaret(cv, leftAlign ? tx + tw + S(10) : anchorX + S(10),
                                  y + S(13), sortDesc_, Col(t.text_primary));
                // 表头与行同高（36）：命中区覆盖整条表头带。
                bookHdrRects_[slot] = widgets::Rect(tx - S(6), y - BookRowPad(), tw + S(12),
                                             TableHeaderH());
            };
            hdr(U8(Tr("stats.book.col.title", "书名")), x + S(2), true, 0, ColTitle);
            hdr(U8(Tr("stats.book.col.pct", "占比")), x + w - S(150), false, 1, ColPct);
            hdr(U8(Tr("stats.book.col.dur", "时长")), x + w - S(2), false, 2, ColDur);
            // 表头站：环画在当前排序列的列头上（键盘用户要知道 Enter 会改哪一列）。
            if (focusIdx_ == kNavCount) {
                const int slot = sortCol_ == ColTitle ? 0 : (sortCol_ == ColPct ? 1 : 2);
                DrawRowFocusRing(cv, bookHdrRects_[slot], S(4), t);
            }
        }
        y += TableHeaderH();
        {
            const auto& books = stats_.perBook.books;
            const int64_t total = std::max<int64_t>(1, stats_.perBook.total_us);
            const int rows = static_cast<int>(order_.size());
            const widgets::Font tf = draw::FontPx(design_metrics::kFontBody);
            const widgets::Font vf = MonoFont(design_metrics::kFontBody, true);
            std::vector<statnum::Parts> pctCol, durCol;
            pctCol.reserve(static_cast<std::size_t>(rows));
            durCol.reserve(static_cast<std::size_t>(rows));
            for (int i = 0; i < rows; ++i) {
                const auto& b = books[static_cast<std::size_t>(
                    stats_bug_old() ? i : order_[static_cast<std::size_t>(i)])];
                pctCol.push_back(statnum::format_percent(static_cast<double>(b.us) / total));
                durCol.push_back(statnum::format_duration(b.us));
            }
            const int pctField = IntFieldPx(cv, pctCol, vf);
            const int durField = IntFieldPx(cv, durCol, vf);
            // 虚拟化：只画视口里的行（整表高 = 行数 × 行高，438 本时 ≈ 14 900 DIP）。
            const int firstRow = BookFirstVisibleRow();
            const int lastRow = BookLastVisibleRow();
            for (int i = firstRow; i <= lastRow && i < rows; ++i) {
                const widgets::Rect rr(x, BookRowTop(i), w, BookRowH());
                // 只记与本视口相交的行：命中表大小恒等于「这一帧看得见的行数」。
                if ((rr.y + rr.height) > ContentTop() && rr.y < ContentTop() + ViewH())
                    bookRows_.push_back(rr);
                if (i == cursorBookRow_) cv.Round(rr, S(design_metrics::kRadius6), Col(t.selection_bg));
                if (i == hoverRow_) cv.Round(rr, S(design_metrics::kRadius6), Col(t.hover_bg));
                if (ListStationFocused() && i == (cursorBookRow_ >= 0 ? cursorBookRow_ : 0))
                    DrawRowFocusRing(cv, rr, S(6), t);
                const auto& b = books[static_cast<std::size_t>(
                    stats_bug_old() ? i : order_[static_cast<std::size_t>(i)])];
                cv.Text(draw::Ellipsize(cv, U8(BookTitle(b.book_key)), tf, w - S(200)),
                        rr.x + S(2), rr.y + BookRowPad(), tf, Col(t.text_primary));
                DrawNumber(cv, pctCol[static_cast<std::size_t>(i)], rr.x + w - S(150),
                           rr.y + BookRowPad(), vf, MonoFont(design_metrics::kFontMeta, false), Col(t.text_secondary),
                           Col(t.text_secondary));
                (void)pctField;
                DrawNumber(cv, durCol[static_cast<std::size_t>(i)], rr.x + w - S(2),
                           rr.y + BookRowPad(), vf, MonoFont(design_metrics::kFontMeta, false), Col(t.text_primary),
                           Col(t.text_secondary));
                (void)durField;
                const int barW = std::max(S(2), static_cast<int>((w - S(200)) * b.us / total));
                cv.Round(widgets::Rect(rr.x + S(2), rr.y + BookRowH() - S(9), barW, S(3)), S(3) / 2.0, ChartInk(t, 0.55));
            }
        }
        y += BooksH() + S(24);

        // 7) 完成率四态（spine_count = 0 记「未知」，不当 0）。
        DrawSectionTitle(cv, x, y, Tr("stats.completion.title", "完成情况"), t,
                         Tr("stats.hint.completion", "按最后位置判定，30 天未打开算弃读；不受范围影响"));
        y += SecTitleH();
        {
            // 窄窗 2×2（与 KPI 同一套「并排改堆叠」口径），宽窗 4 张一排。
            const bool compNarrow = KpiNarrow();
            const int compCols = compNarrow ? 2 : 4;
            const int gap2 = compNarrow ? S(10) : S(16);
            const int cw = (w - gap2 * (compCols - 1)) / compCols;
            const int counts[4] = { stats_.finished, stats_.inProgress, stats_.abandoned,
                                    stats_.completionUnknown };
            const char* keys[4] = { "stats.completion.finished", "stats.completion.in_progress",
                                    "stats.completion.abandoned", "stats.completion.unknown" };
            const char* defs[4] = { "读完", "在读", "弃读", "未知" };
            const int sum = std::max(1, counts[0] + counts[1] + counts[2] + counts[3]);
            const widgets::Font cf = MonoFont(design_metrics::kFontTitle, true);
            for (int i = 0; i < 4; ++i) {
                const widgets::Rect r(x + (i % compCols) * (cw + gap2),
                               y + (i / compCols) * (S(92) + gap2), cw, S(92));
                statnum::Parts cp;
                cp.has_value = true;
                cp.integer = std::to_string(counts[i]);
                cp.unit = Tr("home.unit.books", "本");
                DrawKpiCard(cv, r, Tr(keys[i], defs[i]), cp,
                            IntFieldPx(cv, { cp }, cf), t, false);
                // 卡内进度条与卡的文字同一条左内边距（24），不再比文字更靠左。
                const int barW = cw - S(48);
                cv.Round(widgets::Rect(r.x + S(24), r.y + S(70), barW, S(3)), S(3) / 2.0, Col(t.track_bg));
                const int fillW = std::max(S(0), barW * counts[i] / sum);
                if (fillW > 0) {
                    cv.Round(widgets::Rect(r.x + S(24), r.y + S(70), fillW, S(3)), S(3) / 2.0, ChartStep(t, 2));
                }
            }
        }
    }

    // 阅读节律页：时长趋势（页族书另给页数，文字书只给时长，不造假）。
    void DrawRhythmPage(draw::Canvas& cv, const theme::ThemeTokens& t)
    {
        int x = ContentX();
        int w = ContentW();
        int y = HeaderH() + NavStripH() + S(8) - scroll_;
        if (stats_.empty) {
            DrawRangeEmpty(cv, t);
            return;
        }
        // 5) 时长趋势（页族书另给页数，文字书只给时长，不造假）。
        {
            const bool paged = stats_.trend.pages.is_known();
            DrawSectionTitle(cv, x, y,
                             Tr(paged ? "stats.trend.pages" : "stats.trend.time", "阅读时长趋势"), t,
                             stats_page::trend_bucket_us(days_) > 86400LL * 1000000
                                 ? Tr("stats.hint.trend_week", "每根一周合计")
                                 : Tr("stats.hint.trend_day", "每根一天合计"));
            y += SecTitleH();
            const int h = S(116);
            const auto& buckets = stats_.trend.buckets;
            const int n = static_cast<int>(buckets.size());
            const int shown = std::min(n, std::max(1, w / S(10)));
            const int first = n - shown;
            int64_t maxUs = 1;
            for (int i = first; i < n; ++i) maxUs = std::max(maxUs, buckets[i].us);
            const int bw = std::max(S(3), (w - (shown - 1) * S(3)) / std::max(1, shown));
            for (int i = 0; i < shown; ++i) {
                const int64_t us = buckets[static_cast<std::size_t>(first + i)].us;
                const int bh = static_cast<int>(us * h / maxUs);
                const int bx = x + i * (bw + S(3));
                const widgets::Color tcol =
                    us > 0 ? ChartInk(t, 0.35 + 0.5 * static_cast<double>(us) /
                                             static_cast<double>(std::max<int64_t>(1, maxUs)))
                           : Col(t.track_bg);
                cv.Round(widgets::Rect(bx, y + h - bh, bw, std::max(S(2), bh)), S(design_metrics::kRadius3), tcol);
            }
        }
        y += S(132) + S(24);
    }

    void DrawChapters(draw::Canvas& cv, const widgets::Size& sz, const theme::ThemeTokens& t)
    {
        if (selectedBook_ < 0 || selectedBook_ >= static_cast<int>(stats_.meta.books.size())) {
            DrawEmptyBlock(cv, t, Tr("stats.chapters.empty_title", "还没有选书"),
                           Tr("stats.chapters.select_hint", "在书目页选择一本书查看章节"),
                           Tr("stats.empty.goto_books", "去书目"), EmptyGoBooks);
            return;
        }
        if (chapters_.empty()) {
            DrawEmptyBlock(cv, t, Tr("stats.chapter.empty_book", "这本书还没有章节记录"),
                           Tr("stats.chapter.empty_hint", "读几章再回来，这里会按章列出时长。"),
                           Tr("stats.empty.goto_books", "去书目"), EmptyGoBooks);
            return;
        }
        if (chCols_.c[0].width <= 0) chCols_ = ComputeChCols();
        const ChCols& cc = chCols_;
        const int rowH = ChapterRowH();
        const int top = ContentTop();
        const int first = std::max(0, (scroll_ - S(4)) / rowH);
        const int last = std::min(static_cast<int>(chapterOrder_.size()) - 1, (scroll_ + ViewH()) / rowH + 1);
        const widgets::Font titleF = draw::FontPx(design_metrics::kFontControl);
        const widgets::Font numF = draw::FontPx(design_metrics::kFontBody);

        for (int i = first; i <= last; ++i) {
            const int rowTop = top + S(4) + i * rowH - scroll_;
            const int rowBottom = rowTop + rowH;
            if (rowBottom < top || rowTop > sz.y) continue;
            const chapter_stats::ChapterDuration& ch =
                chapters_[static_cast<std::size_t>(chapterOrder_[static_cast<std::size_t>(i)])];
            const int rowCx = ContentX();
            const int rowCw = ContentW();
            if (i == cursorChRow_)
                cv.Round(widgets::Rect(rowCx, rowTop + S(1), rowCw, rowH - S(3)), S(design_metrics::kRadius8), Col(t.selection_bg));
            if (i == hoverChRow_) {
                cv.Round(widgets::Rect(rowCx, rowTop + S(1), rowCw, rowH - S(3)), S(design_metrics::kRadius8), Col(t.hover_bg));
            }
            if (ChapterStationFocused() && i == cursorChRow_)
                DrawRowFocusRing(cv, widgets::Rect(rowCx, rowTop + S(1), rowCw, rowH - S(3)), S(8), t);
            const int cy = rowTop + rowH / 2;
            // 禁用态：记录里的章与当前书结构对不上时，标题降一档灰（点了不会跳，别装成可点）。
            const bool locatable = ChapterLocatable(i);
            cv.Text(draw::Ellipsize(cv, U8(ChapterTitle(ch)), titleF, cc.c[0].width), cc.c[0].x,
                    TextTop(cv, cy, titleF), titleF,
                    Col(locatable ? t.text_primary : t.text_muted));
            // 占比 = 占本书（本范围内各章之和）。原先按「最长章」为分母，同一个
            // 词在书目页是「占范围总时长」、在这页是「占最长章」，读起来是矛盾的。
            const int pct = chaptersTotalSec_ > 0
                ? static_cast<int>(ch.sec * 100 / chaptersTotalSec_ + 0.5) : 0;
            if (cc.c[1].shown) {
                DrawRight(cv, U8(ui_portable::stats_fmt_duration(ch.sec)), cc.c[1].x + cc.c[1].width - S(4),
                          cy, numF, Col(t.text_primary));
            }
            if (cc.c[2].shown) {
                DrawRight(cv, draw::Format(L"%d%%", pct), cc.c[2].x + cc.c[2].width - S(4),
                          cy, numF, Col(t.text_secondary));
            }
            if (cc.c[3].shown) {
                DrawRight(cv, draw::Format(L"%lld", static_cast<long long>(ch.fragments)),
                          cc.c[3].x + cc.c[3].width - S(4), cy, numF, Col(t.text_secondary));
            }
            cv.Line(rowCx, rowBottom - 1, rowCx + rowCw, rowBottom - 1, Col(t.border), 1.0);
        }
    }

    // ---------------- 阅读节律 ----------------
    // ---------------- 滚动条 ----------------
    // 全套走 scrollbar:: 共用实现（spec §16）：轨 4 / 滑块 4 / 圆角 2 / 右缩 4 / 上下留 4
    // / 滑块最小 28 / 四档 mix(bg,ink) 0.10·0.36·0.52·0.68（不用 accent）。
    // 统计页只关两个阅读专属开关：showTicks=false、拖动章名提示带（这里本就不画）。
    // 可滚区 = 内容区（页头之下到窗口底），与正文列右缘留出净空判据要用的 gap。
    bool ScrollbarVisible() const { return MaxScroll() > 0; }
    scrollbar::Rect ScrollArea() const
    {
        const widgets::Size sz = client_size();
        return scrollbar::Rect{0, ContentTop(), sz.x, std::max(0, sz.y - ContentTop())};
    }
    // 净空 = 轨道左缘 → 正文列右缘。轨道位置按**未降级**档先算一次再定档，避免自引。
    int ScrollGutter() const
    {
        const scrollbar::Metrics base;
        const scrollbar::Rect area = ScrollArea();
        const int trackX = area.right() - base.rightInset - base.trackW;
        return trackX - (ContentX() + ContentW());
    }
    scrollbar::Metrics ScrollMetrics() const { return scrollbar::metrics_for(ScrollGutter()); }
    scrollbar::Range ScrollRange() const
    {
        return scrollbar::Range{scroll_, ViewH(), std::max(1, contentH_)};
    }
    scrollbar::Geometry ScrollGeom() const
    {
        return scrollbar::layout(ScrollArea(), ScrollRange(), ScrollMetrics());
    }
    // 命中热区（与阅读视图同一函数）：左扩 min(8, 净空−2)、右吃满 rightInset，
    // 与正文墨迹相交面积恒为 0。
    bool InScrollZone(const widgets::Point& p) const
    {
        return scrollbar::hit_test(ScrollGeom(), ScrollArea(), ScrollMetrics(),
                                   ContentX() + ContentW(), p.x, p.y);
    }
    void DrawScrollbar(draw::Canvas& cv, const theme::ThemeTokens& t)
    {
        const scrollbar::Geometry g = ScrollGeom();
        if (!g.visible) return;
        scrollbar::draw(cv, g, scrollbar::State{hoverScrollbar_, dragThumb_},
                        scrollbar::palette(t), std::vector<scrollmarks::Mark>{}, false);
    }

    // ---------------- 命中检测 ----------------
    int ButtonAt(const widgets::Point& p) const
    {
        for (int k = 0; k < 3; ++k)
            if (rangeRects_[k].contains(p)) return BtnRange7 + k;
        if (!btnEmpty_.empty() && btnEmpty_.contains(p)) return BtnEmpty;
        // 面包屑前缀与「‹书目」按钮同一条动作：可点区域也算 BtnBack（悬停手型一致）。
        if (!crumbRect_.empty() && crumbRect_.contains(p)) return BtnBack;
        if (btnBack_.contains(p)) return BtnBack;
        if (btnCsv_.contains(p)) return BtnCsv;
        if (btnMd_.contains(p)) return BtnMd;
        return BtnNone;
    }

    int NavAt(const widgets::Point& p) const
    {
        for (int i = 0; i < kNavCount; ++i)
            if (navRects_[i].contains(p)) return i;
        return -1;
    }

    int SortColAt(const widgets::Point& p) const
    {
        if (pageId_ == kBooks) {
            for (int i = 0; i < 3; ++i)
                if (bookHdrRects_[i].contains(p)) return bookSortCols_[i];
            return -1;
        }
        if (p.y < HeaderH() || p.y >= ContentTop()) return -1;
        if (pageId_ == kChapters) {
            const ChCols& cc = chCols_;
            if (p.x >= cc.c[0].x && p.x < cc.c[0].x + cc.c[0].width) return 0;
            for (int i = 1; i <= 3; ++i)
                if (cc.c[i].shown && p.x >= cc.c[i].x && p.x < cc.c[i].x + cc.c[i].width) return i;
        }
        return -1;
    }

    int RowAt(const widgets::Point& p) const
    {
        if (p.y < ContentTop() || p.y >= client_size().y) return -1;
        if (p.x < ContentX() || p.x >= ContentX() + ContentW()) return -1;
        if (pageId_ == kChapters) {
            const int idx = (p.y - ContentTop() + scroll_ - S(4)) / ChapterRowH();
            if (idx >= 0 && idx < static_cast<int>(chapterOrder_.size())) return idx;
        } else if (pageId_ == kBooks && !stats_bug_old()) {
            // 书目页：与章节页同一套算术命中（读本帧几何，不读矩形表）。
            const int rel = p.y - BookRowTop(0);
            if (rel >= 0) {
                const int idx = rel / BookRowH();
                if (idx < std::min<int>(PerBookRows(), static_cast<int>(order_.size()))) return idx;
            }
        } else {
            // 概览页：单册行是下钻入口（点击行 → 该书章节时长）。
            for (std::size_t i = 0; i < bookRows_.size(); ++i)
                if (bookRows_[i].contains(p)) return static_cast<int>(i);
        }
        return -1;
    }

    // 日历格子 / 时段柱：返回命中下标，-1 = 未命中。
    int CalAt(const widgets::Point& p) const
    {
        for (std::size_t i = 0; i < calCells_.size(); ++i)
            if (calCells_[i].contains(p)) return static_cast<int>(i);
        return -1;
    }

    int HourAt(const widgets::Point& p) const
    {
        for (std::size_t i = 0; i < hourBars_.size(); ++i)
            if (hourBars_[i].contains(p)) return static_cast<int>(i);
        return -1;
    }

    void SetHand(bool on)
    {
        if (hand_ == on) return;
        hand_ = on;
        static SDL_Cursor* arrow = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_DEFAULT);
        static SDL_Cursor* hand = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_POINTER);
        SDL_SetCursor(on ? hand : arrow);
    }

    void UpdateHover(const widgets::Point& p)
    {
        int nav = -1, btn = BtnNone, sortCol = -1, row = -1, chRow = -1;
        bool sb = false;
        int cal = -1, hour = -1;
        const bool inSb = ScrollbarVisible() && InScrollZone(p);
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
                        if (pageId_ == kChapters) chRow = r;
                        else row = r;   // 概览页的单册行
                        if (chRow < 0 && row < 0) {
                            cal = CalAt(p);        // 日历精确值
                            if (cal < 0) hour = HourAt(p);
                        }
                    }
                }
            }
        }
        if (cal >= 0 && cal < static_cast<int>(calDays_.size())) {
            const auto& d = calDays_[static_cast<std::size_t>(cal)];
            calHint_ = month_day_of(d.day_num) + " · " +
                       (d.us > 0 ? ui_portable::stats_fmt_duration(d.us / 1000000)
                                 : std::string("—"));
        } else if (cal < 0) {
            calHint_.clear();
        }
        const bool changed = nav != hoverNav_ || btn != hoverBtn_ || sortCol != hoverSortCol_ ||
                             row != hoverRow_ || chRow != hoverChRow_ || sb != hoverScrollbar_ ||
                             cal != hoverCal_ || hour != hoverHour_;
        hoverNav_ = nav;
        hoverBtn_ = btn;
        hoverSortCol_ = sortCol;
        hoverRow_ = row;
        hoverChRow_ = chRow;
        hoverScrollbar_ = sb;
        hoverCal_ = cal;
        hoverHour_ = hour;
        SetHand(nav >= 0 || btn != BtnNone || sortCol >= 0 || row >= 0 || sb || cal >= 0 ||
                hour >= 0);
        if (changed) RequestRepaint();
    }

    // 悬停变化统一走这里：16 ms 内只放行一次整窗重绘，最后一次变化由延迟定时器
    // 兜底（合并不会把最终状态丢掉）。
    void RequestRepaint()
    {
        if (repaintThrottle_.request(NowMs())) {
            ++repaintRequests_;   // 只读插桩：真正放行的重绘请求数
            invalidate();
        } else if (repaintTimer_ && !repaintTimer_->running()) {
            repaintTimer_->start(ui_portable::RepaintThrottle::kMinIntervalMs, true);
        }
    }

    void OnRepaintTimer()
    {
        if (repaintThrottle_.due(NowMs())) {
            ++repaintRequests_;
            invalidate();
        } else if (repaintTimer_) {
            repaintTimer_->start(ui_portable::RepaintThrottle::kMinIntervalMs, true);
        }
    }

    static int64_t NowMs()
    {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    // ---------------- 事件 ----------------
    void OnSize()
    {
        hoverNav_ = hoverBtn_ = hoverSortCol_ = hoverRow_ = hoverChRow_ = -1;
        hoverScrollbar_ = false;
        RecalcLayout();
        // 先重算新尺寸下的上限再夹取，否则 resize 会把阅读统计滚回顶部。
        scroll_ = std::clamp(scroll_, 0, MaxScroll());
        invalidate();
    }

    void OnMotion(const widgets::Point& p)
    {
        if (dragThumb_) {
            // 与阅读视图同一条换算（抓取偏移 → 轨道内位置 → 滚动量）。
            const int ns = scrollbar::pos_from_y(ScrollGeom(), ScrollRange(), p.y, dragGrabDy_);
            if (ns != scroll_) {
                scroll_ = std::clamp(ns, 0, MaxScroll());
                hoverRow_ = -1;
                hoverChRow_ = -1;
                invalidate();
            }
            return;
        }
        UpdateHover(p);
    }

    void OnLeave()
    {
        if (!dragThumb_ && (hoverNav_ >= 0 || hoverBtn_ != BtnNone || hoverSortCol_ >= 0 ||
                            hoverRow_ >= 0 || hoverChRow_ >= 0 || hoverScrollbar_ ||
                            hoverCal_ >= 0 || hoverHour_ >= 0)) {
            hoverNav_ = hoverBtn_ = hoverSortCol_ = hoverRow_ = hoverChRow_ = -1;
            hoverCal_ = hoverHour_ = -1;
            hoverScrollbar_ = false;
            SetHand(false);
            invalidate();
        }
    }

    void OnLeftDown(const widgets::Point& p)
    {
        set_focus();
        if (ScrollbarVisible() && InScrollZone(p)) {
            const scrollbar::Geometry g = ScrollGeom();
            if (!g.thumb.contains(p.x, p.y)) {
                const int travel = std::max(0, g.track.height - g.thumb.height);
                if (travel > 0) {
                    const int ty = std::clamp(p.y - g.thumb.height / 2, g.track.y, g.track.y + travel);
                    const int ns = static_cast<int>(std::lround(
                        static_cast<double>(ty - g.track.y) / travel * MaxScroll()));
                    scroll_ = std::clamp(ns, 0, MaxScroll());
                    invalidate();
                }
            }
            dragThumb_ = true;
            dragGrabDy_ = p.y - ScrollGeom().thumb.y;
            if (widgets::Widget::capture_widget() != this) capture_mouse();
            invalidate();
            return;
        }
    }

    void EndDrag()
    {
        if (!dragThumb_) return;
        dragThumb_ = false;
        if (widgets::Widget::capture_widget() == this) release_mouse();
        invalidate();
    }

    void OnLeftUp(const widgets::Point& p)
    {
        if (dragThumb_) { EndDrag(); return; }
        const int btn = ButtonAt(p);
        if (btn >= BtnRange7 && btn <= BtnRangeAll) { SetRange(btn - BtnRange7); return; }
        if (btn == BtnEmpty) { ActivateEmptyAction(); return; }
        if (btn == BtnCsv || btn == BtnMd) {
            const bool csv = btn == BtnCsv;
            // (1) UI 线程只做「选文件名」：文件框立刻出（不再等聚合与报表装配）。
            std::string path8;
            if (!ui_portable::export_pick_path(csv, path8)) return;
            // (2) 重装配 + 报表构建（书名回填曾是 UI 线程 O(N^2)）全在工作线程。
            auto alive = alive_;
            const int days = days_;
            std::thread([csv, alive, days, path8]() {
                StatsPage fresh;
                stats_page::build(ui_portable::stats_data_dir(), days, nullptr, fresh,
                               stats_page::load_book_words);
                stats_csv::Report rep = ui_portable::build_csv_report(fresh);
                if (!alive->load()) return;
                widgets::App::instance().post([csv, rep = std::move(rep), path8]() mutable {
                    ui_portable::export_write_report(csv, rep, path8);
                });
            }).detach();
            return;
        }
        if (btn == BtnBack) { GoBackToSource(); return; }
        const int nav = NavAt(p);
        if (nav >= 0) { focusIdx_ = nav; SetPage(kNavOrder[nav]); return; }
        const int sc = SortColAt(p);
        if (sc >= 0) {
            if (pageId_ == kBooks) SortBooksBy(sc);
            else SortChaptersBy(sc);
            return;
        }
        const int r = RowAt(p);
        if (r >= 0) {
            if (pageId_ == kChapters) {
                ActivateChapterRow(r);
                return;
            }
            if (r < std::min<int>(PerBookRows(), static_cast<int>(order_.size()))) {
                cursorBookRow_ = r;
                const int meta = RowMetaIndex(r);   // 显示行 → 模型索引（同一份 order_）
                if (meta >= 0) SelectBook(meta, true);
            }
        }
    }

    // ↑/↓ 的行光标：只在书目/章节两张表上接管，其他页面保持原来的滚动语义。
    bool MoveRowCursor(int delta)
    {
        if (pageId_ == kBooks) {
            const int n = PerBookRows();
            if (n <= 0) return false;
            cursorBookRow_ = cursorBookRow_ < 0 ? (delta > 0 ? 0 : n - 1)
                                                : std::clamp(cursorBookRow_ + delta, 0, n - 1);
        } else if (pageId_ == kChapters) {
            const int n = static_cast<int>(chapterOrder_.size());
            if (n <= 0) return false;
            cursorChRow_ = cursorChRow_ < 0 ? (delta > 0 ? 0 : n - 1)
                                            : std::clamp(cursorChRow_ + delta, 0, n - 1);
        } else {
            return false;
        }
        EnsureRowVisible();
        RecalcLayout();
        invalidate();
        return true;
    }

    // Home / End：列表站上跳首末行（其它情形返回 false，保留原来的整页滚动语义）。
    bool MoveRowCursorEdge(bool last)
    {
        if (ChapterStationFocused()) {
            const int n = static_cast<int>(chapterOrder_.size());
            if (n <= 0) return false;
            cursorChRow_ = last ? n - 1 : 0;
            EnsureRowVisible();
            RecalcLayout();
            invalidate();
            return true;
        }
        if (!ListStationFocused()) return false;
        const int n = static_cast<int>(order_.size());
        if (n <= 0) return false;
        cursorBookRow_ = last ? n - 1 : 0;
        EnsureRowVisible();
        RecalcLayout();
        invalidate();
        return true;
    }

    // PageUp / PageDown：列表站上按一屏行数移动行光标。
    bool MoveRowCursorPage(int delta)
    {
        if (ChapterStationFocused()) {
            const int n = static_cast<int>(chapterOrder_.size());
            if (n <= 0) return false;
            const int step = std::max(1, ViewH() / ChapterRowH());
            const int from = cursorChRow_ < 0 ? 0 : cursorChRow_;
            cursorChRow_ = std::clamp(from + delta * step, 0, n - 1);
            EnsureRowVisible();
            RecalcLayout();
            invalidate();
            return true;
        }
        if (!ListStationFocused()) return false;
        const int n = static_cast<int>(order_.size());
        if (n <= 0) return false;
        const int step = std::max(1, ViewH() / BookRowH());
        const int from = cursorBookRow_ < 0 ? 0 : cursorBookRow_;
        cursorBookRow_ = std::clamp(from + delta * step, 0, n - 1);
        EnsureRowVisible();
        RecalcLayout();
        invalidate();
        return true;
    }

    // 行是否落在可视区（自测判据：↑/↓ 之后选中行必须看得见）。
    bool RowVisible(int idx) const
    {
        if (idx < 0) return false;
        const int rowH = (pageId_ == kChapters) ? ChapterRowH() : BookRowH();
        const int top = ContentTop();
        const int rowTop = top + S(4) + idx * rowH - scroll_;
        return rowTop >= top && rowTop + rowH <= top + ViewH();
    }

    // 行光标必须在可视区内：只动 scroll_，不改别的。
    void EnsureRowVisible()
    {
        const int top = ContentTop();
        const int bottom = top + ViewH();
        auto scroll_into = [&](int rowTop, int rowH) {
            const int pad = S(4);
            if (rowTop - pad < top) scroll_ = std::max(0, scroll_ - (top - (rowTop - pad)));
            else if (rowTop + rowH + pad > bottom)
                scroll_ = std::min(MaxScroll(), scroll_ + (rowTop + rowH + pad - bottom));
        };
        if (pageId_ == kChapters && cursorChRow_ >= 0) {
            const int rowH = ChapterRowH();
            const int rowTop = top + S(4) + cursorChRow_ * rowH - scroll_;
            scroll_into(rowTop, rowH);
        } else if (pageId_ == kBooks && cursorBookRow_ >= 0) {
            scroll_into(BookRowTop(cursorBookRow_), BookRowH());
        }
    }

    // 章节页一行 → 打开那本书并落到该章章首（与目录点同一落点口径：nav_go_anchor）。
    // 这一章能不能定位：记录里的 spineId 必须落在「本书 spine 数」之内。
    // spineCount <= 0 = 记录里没有章数（旧数据）⇒ 未知，放行，真开书后由下面那道权威校验兜底。
    bool ChapterLocatable(int orderIdx) const
    {
        const int spine = ChapterSpineAtRow(orderIdx);
        if (spine < 0) return false;
        int known = -1;
        if (ui_portable::g_host.active && ui_portable::g_host.active->book &&
            ui_portable::g_host.active->book->get_book_path() == selectedPath_) {
            known = static_cast<int>(ui_portable::g_host.active->book->get_spine().size());
        } else if (selectedBook_ >= 0 &&
                   selectedBook_ < static_cast<int>(stats_.meta.books.size())) {
            known = stats_.meta.books[static_cast<std::size_t>(selectedBook_)].spineCount;
        }
        if (known <= 0) return true;
        return spine < known;
    }

    // 点 / Enter 一行章节：能定位就跳；不能定位就只选中并说明原因（不写「已跳到」——那句会说谎）。
    void ActivateChapterRow(int row)
    {
        if (row < 0 || row >= static_cast<int>(chapterOrder_.size())) return;
        cursorChRow_ = row;
        if (!ChapterLocatable(row)) {
            jumpFail_ += 1;
            ui_portable::status_text(
                Tr("stats.chapters.unlocatable", "该书记录的章节与当前结构不一致，无法定位"));
            RecalcLayout();
            invalidate();
            return;
        }
        JumpToChapter(row);
    }

    void JumpToChapter(int orderIdx)
    {
        if (orderIdx < 0 || orderIdx >= static_cast<int>(chapterOrder_.size())) return;
        const auto& ch = chapters_[static_cast<std::size_t>(chapterOrder_[static_cast<std::size_t>(orderIdx)])];
        // 自测只读：记下「被请求跳到的章」。没有宿主 / 书不在盘上时真实跳转会静默失败，
        // 所以「焦点 Enter 与行光标 Enter 是否同一动作」用请求目标比，不能用落点比。
        jumpReqRow_ = orderIdx;
        jumpReqSpine_ = ch.spineId;
        ++jumpCalls_;
        const std::string path = selectedPath_;
        if (path.empty() || ch.spineId < 0) return;
        const bool same = ui_portable::g_host.active && ui_portable::g_host.active->book &&
                          ui_portable::g_host.active->book->get_book_path() == path;
        if (!same && !ui_portable::open_book(path)) return;
        // 权威校验：这本书**现在**有多少章。越界就不跳，也绝不写「已跳到该章」。
        const int spineCount = (ui_portable::g_host.active && ui_portable::g_host.active->book)
                                   ? static_cast<int>(ui_portable::g_host.active->book->get_spine().size())
                                   : 0;
        if (spineCount > 0 && ch.spineId >= spineCount) {
            jumpFail_ += 1;
            ui_portable::status_text(
                Tr("stats.chapters.unlocatable", "该书记录的章节与当前结构不一致，无法定位"));
            invalidate();
            return;
        }
        ui_portable::nav_go_anchor(ch.spineId, 0.0);
        jumpOk_ += 1;
        ui_portable::status_text(Tr("stats.chapters.jumped", "已跳到该章"));
        if (!testNoClose_) {
            if (widgets::Widget* tl = top_level()) tl->close();
        }
    }

    // 空态主操作的去向：三个空态共用一颗按钮，去向由当前空态决定。
    void ActivateEmptyAction()
    {
        switch (emptyAct_) {
        case EmptyOpenFile:
            if (widgets::Widget* tl = top_level()) tl->close();
            ui_portable::open_file_dialog();
            return;
        case EmptyAllRange: SetRange(kRangeAll); return;
        case EmptyGoBooks:  SetPage(kBooks);     return;
        default: return;
        }
    }

    void OnWheel(float dy)
    {
        if (!ScrollbarVisible()) return;
        int d = static_cast<int>(std::lround(static_cast<double>(dy) / 120.0 * S(72)));
        if (d == 0 && dy != 0.0f) d = dy > 0.0f ? S(24) : -S(24);
        ScrollTo(scroll_ + d);
        const widgets::Point pt(0, 0);
        UpdateHover(pt);
    }

    void OnCaptureLost()
    {
        dragThumb_ = false;
        invalidate();
    }

    // 键处理的可测内核：自测与真实事件走同一份逻辑（事件壳只做转发）。
    bool HandleKey(int code, bool shift, bool ctrl)
    {
        (void)ctrl;
        switch (code) {
        case SDLK_ESCAPE:
            if (dragThumb_) { EndDrag(); return true; }
            if (pageId_ == kChapters) { GoBackToSource(); return true; }
            if (widgets::Widget* tl = top_level()) tl->close();
            return true;
        case SDLK_BACKSPACE:
            if (pageId_ == kChapters) { GoBackToSource(); return true; }
            break;
        case SDLK_PAGEUP:
            if (MoveRowCursorPage(-1)) return true;
            ScrollTo(scroll_ - std::max(S(40), ViewH() - S(48)));
            return true;
        case SDLK_PAGEDOWN:
            if (MoveRowCursorPage(1)) return true;
            ScrollTo(scroll_ + std::max(S(40), ViewH() - S(48)));
            return true;
        case SDLK_HOME:
            if (MoveRowCursorEdge(false)) return true;
            ScrollTo(0);
            return true;
        case SDLK_END:
            if (MoveRowCursorEdge(true)) return true;
            ScrollTo(MaxScroll());
            return true;
        case SDLK_UP:
            if (MoveRowCursor(-1)) return true;
            ScrollTo(scroll_ - S(48));
            return true;
        case SDLK_DOWN:
            if (MoveRowCursor(1)) return true;
            ScrollTo(scroll_ + S(48));
            return true;
        case SDLK_RETURN:
            // 行光标优先：焦点环是 Tab 导航，行光标是「表内选择」，两者入口不同。
            if (pageId_ == kChapters && cursorChRow_ >= 0) { ActivateChapterRow(cursorChRow_); return true; }
            if (pageId_ == kBooks && cursorBookRow_ >= 0) {
                if (cursorBookRow_ < PerBookRows()) {
                    const int meta = RowMetaIndex(cursorBookRow_);
                    if (meta >= 0) SelectBook(meta, true);
                }
                return true;
            }
            if (pageId_ == kBooks && focusIdx_ == kNavCount) {
                if (shift) {
                    SortBooksBy(sortCol_);   // 同列再点一次 = 翻转方向
                } else {
                    const int cur = sortCol_ == ColTitle ? 0 : (sortCol_ == ColPct ? 1 : 2);
                    SortBooksBy(bookSortCols_[(cur + 1) % 3]);
                }
                return true;
            }
            if (focusIdx_ >= 0) { ActivateFocus(); return true; }
            if (pageId_ != kChapters && hoverRow_ >= 0) {
                const int meta = RowMetaIndex(hoverRow_);
                if (meta >= 0) SelectBook(meta, true);
                return true;
            }
            break;
        case SDLK_TAB: {
            // 焦点顺序沿视觉顺序走；Shift-Tab 反向。焦点在单册行时按 Enter 下钻。
            const int count = focus_count();
            if (count <= 0) return false;
            const bool back = shift;
            if (focusIdx_ < 0) focusIdx_ = back ? count - 1 : 0;
            else focusIdx_ = (focusIdx_ + (back ? -1 : 1) + count) % count;
            if (ListStationFocused() && cursorBookRow_ < 0 && !order_.empty())
                cursorBookRow_ = 0;
            if (ChapterStationFocused() && cursorChRow_ < 0 && !chapterOrder_.empty())
                cursorChRow_ = 0;   // 进列表站先落第一行（与书目页同一行为）
            if (ChapterStationFocused()) EnsureRowVisible();
            RecalcLayout();
            invalidate();
            return true;
        }
        default: break;
        }
        return false;
    }

    void OnKey(const SDL_Event& e)
    {
        if (e.type != SDL_EVENT_KEY_DOWN) return;
        HandleKey(e.key.key, (e.key.mod & SDL_KMOD_SHIFT) != 0, (e.key.mod & SDL_KMOD_CTRL) != 0);
    }

private:
    StatsPage stats_;
    int days_ = 7;
    std::shared_ptr<std::atomic<bool>> cancel_;
    std::vector<int> order_;
    std::vector<widgets::Rect> bookRows_;   // 概览页单册行的命中区（下钻用）
    std::vector<widgets::Rect> calCells_;   // 日历格子命中区
    std::vector<readstats::DayBucket> calDays_;
    std::vector<widgets::Rect> hourBars_;   // 时段柱命中区
    std::string calHint_;            // 日历 hover 的精确值文案
    std::vector<chapter_stats::ChapterDuration> chapters_;
    std::vector<int> chapterOrder_;
    std::string selectedPath_;
    std::string loadedPath_;
    int64_t loadedChapterEpoch_ = -1;   // 章节装载时该书的写入序（缓存键的「新数据」那一半）
    std::map<std::string, std::string> titleByPath_;   // path -> 非空书名（ApplyLoaded 建一次）
    size_t titleMapEpoch_ = 0;                        // 建表时的书目数（诊断用）
    mutable int64_t titleMapMisses_ = 0;              // 表未命中次数（判据：必须 0）
    int64_t chaptersTotalSec_ = 0;   // 本书各章时长之和（章节页「占比」的分母）

    int pageId_ = kRange7;
    int sortCol_ = ColDur;
    bool sortDesc_ = true;
    int chSortCol_ = 1;
    bool chSortDesc_ = true;
    int range_ = kRange30;      // 当前范围（标题行右侧芯片）
    widgets::Rect btnEmpty_;           // 空态主操作命中区（draw 时重算）
    int emptyAct_ = EmptyNone;  // 当前空态按钮的去向
    std::string testBookPath_;  // 出图钩子注入的「当前打开的书」
    bool testNoClose_ = false;  // 自测里跳转后不关窗（否则 this 会在测试中途被销毁）
    int cursorChRow_ = -1;      // 章节页行光标（↑/↓ 移动，Enter/点击落到阅读位置）
    int cursorBookRow_ = -1;    // 书目页行光标（显示行号，映射到模型索引要过 order_）
    int jumpReqRow_ = -1;       // 自测只读：最后一次被请求跳转的章（显示行 / spineId）
    int jumpReqSpine_ = -1;
    int jumpCalls_ = 0;
    int jumpOk_ = 0;            // 自测只读：真的跳到（nav_go_anchor 交付）的次数
    int jumpFail_ = 0;          // 自测只读：因记录与当前结构不一致被拒的次数
    widgets::Rect bookHdrRects_[3];    // 书目页表头命中区（书名/占比/时长）
    static constexpr int bookSortCols_[3] = { ColTitle, ColPct, ColDur };
    widgets::Rect rangeRects_[3];      // 范围芯片命中区
    int selectedBook_ = -1;
    int prevPage_ = kOverview;      // D7：来处页（返回时回去的那一页）
    PageView views_[4];             // D7：每页视图快照（滚动 / 排序 / 选中键）
    widgets::Rect crumbRect_;              // 面包屑「书目 ›」的命中区

    int contentH_ = 0;
    int scroll_ = 0;
    bool dumpMode_ = false;

    widgets::Rect navRects_[kNavCount];
    widgets::Rect btnBack_;
    widgets::Rect btnCsv_;
    widgets::Rect btnMd_;
    BookCols bookCols_;
    ChCols chCols_;

    int hoverNav_ = -1;
    int hoverBtn_ = BtnNone;
    int hoverSortCol_ = -1;
    int hoverRow_ = -1;
    int hoverChRow_ = -1;
    int hoverCal_ = -1;
    int hoverHour_ = -1;
    int focusIdx_ = -1;   // 键盘焦点：0..2 范围切换，之后是单册行
    bool hoverScrollbar_ = false;
    bool hand_ = false;

    bool dragThumb_ = false;
    int dragGrabDy_ = 0;

    // SIMP-79 只读插桩：书名回填的调用/全库比较次数与悬停重绘请求数（判据用，不参与绘制）。
    mutable int64_t titleLookups_ = 0;
    mutable int64_t titleMetaComparisons_ = 0;   // 新表路径下恒 0（没有全库扫了）
    mutable int64_t repaintRequests_ = 0;

    ui_portable::RepaintThrottle repaintThrottle_;
    widgets::Timer* repaintTimer_ = nullptr;

    // 异步装载（SIMP-18 S1）：alive_ 供工作线程判断面板是否还在。
    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
    bool loading_ = false;
    bool forceSync_ = false;
    LoadGate loadGate_;      // 全量数据装载
    LoadGate chapterGate_;   // 章节列表装载
};

widgets::Widget* g_win = nullptr;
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
    widgets::Widget* w = g_win;
    g_win = nullptr;
    g_panel = nullptr;
    delete w;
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
        g_win->invalidate();
        g_win->show(true);
        if (g_panel) g_panel->set_focus();
        return;
    }

    const std::string title = Tr("stats.title", "阅读统计");
    g_win = new widgets::Widget(nullptr, widgets::Rect(0, 0, 1000, 740),
                                widgets::kTopLevel | widgets::kBorderNone);
    g_win->set_title(title);
    draw::ApplyAppIcon(g_win);
    SDL_Rect bounds{};
    const SDL_DisplayID disp = SDL_GetPrimaryDisplay();
    if (disp != 0 && SDL_GetDisplayUsableBounds(disp, &bounds))
        g_win->set_position(bounds.x + (bounds.w - 1000) / 2, bounds.y + (bounds.h - 740) / 2);
    g_panel = new StatsPanel(g_win, page);
    g_panel->set_rect(widgets::Rect(0, 0, 1000, 740));

    g_theme_sub = theme_mgr::subscribe([] {
        if (g_panel) g_panel->ReloadTheme();
    });
    g_win->show(true);
    g_panel->set_focus();
}

void close() { do_close(); }

bool is_open() { return g_win != nullptr; }

// 钩子自测入口：焦点环与 hover 命中（无鼠标注入时用同一份逻辑驱动）。
std::string input_selftest()
{
    widgets::Widget frame(nullptr, widgets::Rect(0, 0, 1000, 740),
                          widgets::kTopLevel | widgets::kBorderNone);
    frame.show(false);
    StatsPanel panel(&frame, 0);
    panel.set_rect(widgets::Rect(0, 0, 1000, 740));
    panel.EnableSyncLoad();
    return panel.RunInputTest();
}

// 钩子自测入口：同一实例里快速切范围，返回「最终档位 / 显示值 / 该档应有值」。
std::string switch_selftest(const std::vector<int>& pages, int settle_ms)
{
    widgets::Widget frame(nullptr, widgets::Rect(0, 0, 1000, 740),
                          widgets::kTopLevel | widgets::kBorderNone);
    frame.show(false);
    StatsPanel panel(&frame, 0);
    panel.set_rect(widgets::Rect(0, 0, 1000, 740));
    return panel.RunSwitchTest(pages, settle_ms);
}

std::string bug_selftest()
{
    widgets::Widget frame(nullptr, widgets::Rect(0, 0, 1000, 740),
                          widgets::kTopLevel | widgets::kBorderNone);
    frame.show(false);
    StatsPanel panel(&frame, 1);
    panel.set_rect(widgets::Rect(0, 0, 1000, 740));
    panel.EnableSyncLoad();
    return panel.RunBugTest();
}

bool render_page_png(const std::string& path_utf8, int scroll_y, int page,
                     int book_index, int sort_col, int sort_desc,
                     const std::string& current_book, int win_w, int win_h, int cursor_row)
{
    // 窗口尺寸由调用方给（交付图是 1280x800）；缺省沿用旧口径 1000x740。
    const widgets::Size sz(win_w > 0 ? win_w : 1000, win_h > 0 ? win_h : 740);
    widgets::Widget frame(nullptr, widgets::Rect(0, 0, sz.x, sz.y),
                          widgets::kTopLevel | widgets::kBorderNone);
    frame.show(false);
    StatsPanel panel(&frame, page);
    panel.EnableSyncLoad();
    panel.set_rect(widgets::Rect(0, 0, sz.x, sz.y));
    if (!current_book.empty()) panel.SetCurrentBookForTest(current_book);
    if (sort_col >= 0) panel.SetSortForTest(sort_col, sort_desc != 0);
    if (book_index >= 0) panel.OpenBookForTest(book_index);
    // 行光标放在最后：OpenBookForTest 会切页，切页会重置光标。
    if (cursor_row >= 0) panel.SetCursorRowForTest(cursor_row);

    // 位图按设备像素分配 + DC 同倍率绘制（同 SettingsWindow::render_page_png 的口径）。
    // 24 位：GDI 文本绘制不写 alpha，32 位位图存 PNG 后文字会被透明通道吞掉。
    const double scale = plat::ui_scale_factor();
    const int pw = static_cast<int>(std::ceil(sz.x * scale));
    const int ph = static_cast<int>(std::ceil(sz.y * scale));
    SDL_Surface* surf = SDL_CreateSurface(pw, ph, SDL_PIXELFORMAT_RGBA32);
    if (!surf) return false;
    {
        widgets::Canvas mc(surf, scale);
        panel.RenderForDump(mc, scroll_y);
        mc.present(surf);
    }
    widgets::Image img(pw, ph);
    bool ok = img.ok() && SDL_ConvertPixels(pw, ph, surf->format, surf->pixels, surf->pitch,
                                            SDL_PIXELFORMAT_RGB24, img.data(), pw * 3);
    SDL_DestroySurface(surf);
    if (ok) ok = img.save_png(path_utf8);
    return ok;
}

// SIMP-79：书名回填插桩入口（frames 帧书目页渲染，回读比较次数）。
std::string title_map_selftest(int frames)
{
    widgets::Widget frame(nullptr, widgets::Rect(0, 0, 1000, 740),
                          widgets::kTopLevel | widgets::kBorderNone);
    frame.show(false);
    StatsPanel panel(&frame, 1);
    panel.set_rect(widgets::Rect(0, 0, 1000, 740));
    panel.EnableSyncLoad();
    return panel.RunTitleMapTest(frames);
}

// SIMP-79：导出报表装配成本入口（合成 books 本书的 StatsPage，量 build_csv_report）。
std::string export_build_selftest(int books)
{
    if (books <= 0) books = 1;
    StatsPage page;
    page.days = 30;
    page.meta.books.reserve(static_cast<std::size_t>(books));
    page.perBook.books.reserve(static_cast<std::size_t>(books));
    for (int i = 0; i < books; ++i) {
        stats_model::BookStat b;
        b.path = "C:/books/book_" + std::to_string(i) + ".epub";
        b.title = "书 " + std::to_string(i);
        b.author = "作者 " + std::to_string(i);
        b.openCount = i % 5;
        b.totalWords = 1000 * i;
        page.meta.books.push_back(std::move(b));
        readstats::BookTotals t;
        t.book_key = "C:/books/book_" + std::to_string(i) + ".epub";
        t.us = static_cast<int64_t>(books - i) * 1000000;
        t.sessions = 1 + i % 3;
        t.first_us = 1766000000000000LL;
        t.last_us = 1766000000000000LL;
        page.perBook.books.push_back(std::move(t));
    }
    const auto began = std::chrono::steady_clock::now();
    const stats_csv::Report rep = ui_portable::build_csv_report(page);
    const int64_t us = std::chrono::duration_cast<std::chrono::microseconds>(
                           std::chrono::steady_clock::now() - began).count();
    char buf[256];
    std::snprintf(buf, sizeof(buf), "books=%d rows=%d report_build_us=%lld\n",
                  books, static_cast<int>(rep.books.size()), static_cast<long long>(us));
    return buf;
}

// SIMP-79：悬停重绘合并入口（横扫 rows 行，回读重绘请求数）。
std::string hover_sweep_selftest(int rows)
{
    widgets::Widget frame(nullptr, widgets::Rect(0, 0, 1000, 740),
                          widgets::kTopLevel | widgets::kBorderNone);
    frame.show(false);
    StatsPanel panel(&frame, 1);
    panel.set_size(1000, 740);
    panel.EnableSyncLoad();
    return panel.RunHoverSweepTest(rows);
}

} // namespace stats_win
