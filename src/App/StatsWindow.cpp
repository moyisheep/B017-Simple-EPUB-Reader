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

// StatsPanel 的类体在 StatsPanel.h（先提出来，下一步再把方法搬到 .cpp）。
#include "StatsPanel.h"

widgets::Widget* g_win = nullptr;
StatsPanel* g_panel = nullptr;
int g_theme_sub = 0;

void do_close();

class StatsWinWindow final : public widgets::Widget {
public:
    using widgets::Widget::Widget;
    bool on_event(const SDL_Event& e) override
    {
        if (e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) { do_close(); return true; }
        if (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_ESCAPE) { do_close(); return true; }
        if (e.type == SDL_EVENT_WINDOW_RESIZED) {
            const widgets::Size cs = client_size();
            for (widgets::Widget* ch : children())
                ch->set_rect(widgets::Rect(0, 0, cs.x, cs.y));
        }
        return false;
    }
};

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
        if (g_win->sdl_window()) SDL_RaiseWindow(g_win->sdl_window());
        if (g_panel) g_panel->set_focus();
        return;
    }

    const std::string title = Tr("stats.title", "阅读统计");
    g_win = new StatsWinWindow(nullptr, widgets::Rect(0, 0, 1000, 740),
                               widgets::kTopLevel | widgets::kWantChars);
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
    if (g_win->sdl_window()) SDL_RaiseWindow(g_win->sdl_window());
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
