// GotoCommands.cpp —— Ctrl+G 快速跳转的外壳接线（见 GotoCommands.h 的三条职责）。
#include "GotoCommands.h"

#include "GotoBar.h"
#include "GotoResolver.h"
#include "HostInternal.h"
#include "HostState.h"
#include "TocModel.h"

#include "../Core/Lang.h"
#include "../Core/Theme.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <wx/wx.h>

using namespace ui_portable;

namespace {

GotoBar* g_bar = nullptr;
wxTimer* g_blurTimer = nullptr;
std::vector<goto_jump::Candidate> g_candidates;
std::string g_lastError;
double g_lastRefreshMs = 0.0;   // 最近一次按键（解析 + 候选重算）耗时，钩子取证用

// sled：章表缓存。8.9 万个标题的书里，每敲一个键都全表扫描（并查重）是真实的输入
// 延迟；模型身份（地址 + 版本）不变时复用同一份章表。SR_GOTO_NO_CACHE=1 强制走
// 旧路径，供同二进制 A/B 对照（见报告 §28 的按键耗时）。
const std::vector<int>& chapter_spines()
{
    static const void* cachedId = nullptr;
    static int cachedVersion = -1;
    static std::vector<int> cached;
    const void* id = g_host.toc ? static_cast<const void*>(&g_host.toc->GetModel()) : nullptr;
    const int version = g_host.toc ? g_host.toc->ModelVersion() : -1;
    const bool noCache = std::getenv("SR_GOTO_NO_CACHE") != nullptr;
    if (!noCache && id && id == cachedId && version == cachedVersion) return cached;

    std::vector<int> out;
    if (g_host.toc) {
        const toc_model::Model& m = g_host.toc->GetModel();
        std::vector<char> seen(static_cast<std::size_t>(std::max(0, static_cast<int>(m.spineFirst.size()))), 0);
        for (const toc_model::Node& n : m.nodes) {
            if (n.note || n.spine < 0) continue;
            if (static_cast<std::size_t>(n.spine) < seen.size()) {
                if (seen[static_cast<std::size_t>(n.spine)]) continue;
                seen[static_cast<std::size_t>(n.spine)] = 1;
            } else if (std::find(out.begin(), out.end(), n.spine) != out.end()) {
                continue;
            }
            out.push_back(n.spine);
        }
    }
    cached = std::move(out);
    cachedId = id;
    cachedVersion = version;
    return cached;
}

// 该书的「页」是什么：竖排 = 本章列组；页族（PDF/CBZ/DjVu/FXL）= spine；其它流式书没有页。
bool vertical_paged() { return reading_vertical_active() && g_host.active->verticalLayoutValid; }

bool page_units()
{
    if (!g_host.active->book) return false;
    return vertical_paged() || g_host.active->book->is_paged() || g_host.active->book->is_fxl() ||
           single_page_geometry_active();
}

int page_total()
{
    if (!g_host.active->book) return 0;
    if (vertical_paged()) return std::max(1, vertical_page_count());
    return static_cast<int>(g_host.active->book->get_spine().size());
}

std::string tr_utf8(const char* key) { return std::string(lang::tr(key)); }

// 语言包里的 %1 是占位符（与 search.progress 同一套约定）：替换掉再显示，
// 直接拼数字会露出「第 %1 章 3」这种原文（真机截图踩过）。
std::string with_number(std::string text, const std::string& num)
{
    const std::size_t pos = text.find("%1");
    if (pos != std::string::npos) text.replace(pos, 2, num);
    return text;
}

std::string numbered(const char* key, int n) { return with_number(tr_utf8(key), std::to_string(n)); }

bool focus_inside_goto()
{
    wxWindow* w = wxWindow::FindFocus();
    while (w) {
        if (w == g_bar) return true;
        w = w->GetParent();
    }
    return false;
}

void position_goto()
{
    if (!g_bar || !g_host.canvasWrap) return;
    g_bar->RelayoutPublic();
}

// 候选行：主行 = 目标，次行 = 说明（章节标题 / 总数 / 本章列组）。
std::vector<GotoBar::Row> build_rows()
{
    std::vector<GotoBar::Row> rows;
    const std::vector<int>& spines = chapter_spines();
    for (const goto_jump::Candidate& c : g_candidates) {
        GotoBar::Row r;
        switch (c.kind) {
        case goto_jump::Kind::page:
            r.label = numbered("ui.goto.page", c.page);
            r.hint = numbered("ui.goto.of_total", page_total());
            break;
        case goto_jump::Kind::chapter:
            r.label = numbered("ui.goto.chapter", c.chapter);
            if (c.chapter >= 1 && c.chapter <= static_cast<int>(spines.size()) && g_host.toc) {
                const toc_model::Model& m = g_host.toc->GetModel();
                for (const toc_model::Node& n : m.nodes) {
                    if (n.note || n.spine != spines[static_cast<size_t>(c.chapter - 1)]) continue;
                    r.hint = n.label;
                    break;
                }
            }
            break;
        case goto_jump::Kind::percent: {
            char num[16];
            std::snprintf(num, sizeof(num), "%.0f", c.ratio * 100.0);
            r.label = with_number(tr_utf8("ui.goto.percent"), num);
            break;
        }
        }
        rows.push_back(std::move(r));
    }
    return rows;
}

void refresh_rows()
{
    const auto t0 = std::chrono::steady_clock::now();
    struct Timer {
        std::chrono::steady_clock::time_point t0;
        ~Timer() {
            g_lastRefreshMs = std::chrono::duration<double, std::milli>(
                                  std::chrono::steady_clock::now() - t0).count();
        }
    } timer{t0};
    if (!g_bar) return;
    const std::string text = g_bar->Input();
    g_candidates.clear();
    g_lastError.clear();
    std::vector<GotoBar::Row> rows;
    std::string emptyHint;
    int def = 0;
    if (text.empty()) {
        // 还没输入：原因码照记（dump 的 err 不许空），但候选区不再重复一行说明——
        // 输入行的占位提示（ui.goto.hint）已经把格式说清了。
        g_lastError = tr_utf8("ui.goto.none");
    } else {
        const goto_jump::Result r = goto_jump::resolve(
            text, page_units(), page_total(), static_cast<int>(chapter_spines().size()));
        g_candidates = r.candidates;
        g_lastError = r.error;
        rows = build_rows();
        if (rows.empty()) emptyHint = r.error.empty() ? tr_utf8("ui.goto.empty") : r.error;
        else def = goto_jump::default_candidate_index(r, page_units());
    }
    g_bar->SetRows(std::move(rows), emptyHint);   // SetRows 会把选中复位到第 0 行
    if (def > 0) g_bar->SelectRow(def);
}

// 落到目标：条条路径都要有可断言的落点（spine / 竖排列组 / 全书进度）。
bool apply_candidate(const goto_jump::Candidate& c)
{
    TabState* a = g_host.active;
    if (!a || !a->book) return false;
    const int spineCount = static_cast<int>(a->book->get_spine().size());
    if (spineCount <= 0) return false;
    switch (c.kind) {
    case goto_jump::Kind::percent:
        jump_to_ratio(std::clamp(c.ratio, 0.0, 1.0));
        return true;
    case goto_jump::Kind::chapter: {
        const std::vector<int>& spines = chapter_spines();
        if (c.chapter < 1 || c.chapter > static_cast<int>(spines.size())) return false;
        nav_go_anchor(spines[static_cast<size_t>(c.chapter - 1)], 0.0);
        return true;
    }
    case goto_jump::Kind::page: {
        if (vertical_paged()) {
            // 竖排：页码 = 本章第 N 个列组。走 vertical_page_turn 这一条既有原语，
            // 不自己算 pageW×N，避免与「末页 scroll 钳在 maxX」的口径分叉。
            const int total = std::max(1, vertical_page_count());
            const int want = std::clamp(c.page - 1, 0, total - 1);
            for (int guard = 0; guard < total + 2 && vertical_page_index() != want; ++guard)
                vertical_page_turn(vertical_page_index() < want ? 1 : -1);
            return vertical_page_index() == want;
        }
        nav_go_anchor(std::clamp(c.page - 1, 0, spineCount - 1), 0.0);
        return true;
    }
    }
    return false;
}

} // namespace

void goto_open()
{
    if (!g_host.canvasWrap) return;
    if (!g_bar) {
        g_bar = new GotoBar(g_host.canvasWrap);
        g_bar->OnChange = [] { refresh_rows(); };
        g_bar->OnSubmit = [] { goto_submit(); };
        g_bar->OnCancel = [] { goto_close(); };
        g_bar->OnActivate = [](int row) {
            if (row < 0 || row >= static_cast<int>(g_candidates.size())) return;
            const goto_jump::Candidate c = g_candidates[static_cast<size_t>(row)];
            if (apply_candidate(c)) goto_close();
        };
        g_blurTimer = new wxTimer(g_bar);
        g_bar->Bind(wxEVT_TIMER, [](wxTimerEvent&) {
            if (!focus_inside_goto()) goto_close();
        }, g_blurTimer->GetId());
    }
    g_bar->SetInput(std::string());
    refresh_rows();
    g_bar->Show();
    g_bar->RelayoutPublic();
    g_bar->Raise();
    g_bar->FocusInput();
    if (g_blurTimer) g_blurTimer->Start(200);   // 失焦收起（点击阅读区/切走时自动关）
    if (!g_bar->IsShown()) {
        // 不静默：浮层没真正显示出来时留一条痕迹（本机 wx 兼容层的 Show 是空桩类的坑见过）。
        std::fprintf(stderr, "[goto] bar did not become visible\n");
    }
}

void goto_close()
{
    if (g_blurTimer) g_blurTimer->Stop();
    if (g_bar && g_bar->IsShown()) g_bar->Hide();
    g_candidates.clear();
    if (g_host.canvas) g_host.canvas->SetFocus();   // 关闭后正文仍可翻页
}

bool goto_is_open() { return g_bar && g_bar->IsShown(); }

bool goto_input_focused() { return g_bar && g_bar->InputFocused(); }

wxWindow* goto_window() { return g_bar; }

void goto_set_text(const std::string& utf8)
{
    if (!g_bar) return;
    g_bar->SetInput(utf8);
    refresh_rows();
}

void goto_move(int delta)
{
    if (!g_bar) return;
    g_bar->MoveSelection(delta);
}

void goto_submit()
{
    if (!g_bar) return;
    const int sel = g_bar->Selected();
    if (sel < 0 || sel >= static_cast<int>(g_candidates.size())) {
        // 越界/无法识别：不静默、不关窗，把原因留在候选区（refresh_rows 已填 emptyHint）。
        refresh_rows();
        return;
    }
    const goto_jump::Candidate c = g_candidates[static_cast<size_t>(sel)];
    if (apply_candidate(c)) goto_close();
}

std::string goto_state_dump(const char* tag)
{
    int spine = -1, pg = -1, total = -1;
    double scroll = 0.0, docH = 0.0;
    if (g_host.active && g_host.active->book) {
        spine = g_host.active->cur_spine;
        scroll = static_cast<double>(g_host.active->scroll_y);
        docH = static_cast<double>(g_host.active->doc_h);
    }
    int sf = 0, sl = 0, st = 0;
    const bool haveSpan = status_page_span(sf, sl, st);
    pg = haveSpan ? sf : current_page_number();
    total = haveSpan ? st : 0;
    const int vp = vertical_paged() ? vertical_page_index() + 1 : 0;
    const int vt = vertical_paged() ? vertical_page_count() : 0;
    char buf[768];
    std::snprintf(buf, sizeof(buf),
                  "tag=%s open=%d input=[%s] cand=%d sel=%d spine=%d pg=%d total=%d vertpage=%d "
                  "verttotal=%d ratio=%.4f scroll=%.1f doc_h=%.1f metrics=%d cw=%d ch=%d "
                  "cols=%d colw=%.1f pagew=%.1f refresh_ms=%.2f err=[%s]",
                  tag ? tag : "-", goto_is_open() ? 1 : 0, g_bar ? g_bar->Input().c_str() : "",
                  static_cast<int>(g_candidates.size()), g_bar ? g_bar->Selected() : -1, spine, pg,
                  total, vp, vt, static_cast<double>(nav_ratio_now()), scroll, docH,
                  book_metrics_active() ? 1 : 0,
                  g_host.canvas ? g_host.canvas->GetClientSize().GetWidth() : 0,
                  g_host.canvas ? g_host.canvas->GetClientSize().GetHeight() : 0,
                  static_cast<int>(g_host.active ? g_host.active->verticalLayout.columns.size() : 0),
                  static_cast<double>(g_host.active ? g_host.active->verticalLayout.column_width : 0.0f),
                  static_cast<double>(vertical_page_width()), g_lastRefreshMs,
                  g_lastError.c_str());
    return std::string(buf);
}
