// TocListView.cpp —— 目录栏自绘扁平分级列表实现（UI 重设计批 6）。
#include "TocListView.h"
#include "HostInternal.h"   // ui_portable::g_host.active->book：表头取书名（Q-37）

#include "../Core/Lang.h"
#include "../Platform/Platform.h"   // plat::ui_scale_factor：离屏合成按设备像素分配位图

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include "DesignMetrics.h"

namespace {

// 折行诊断（默认关）：SR_TOC_WRAPDBG=1 时在 stderr 打 room / textW / lines 与重建宽度，
// 用来分辨「行高在旧宽度上算过」与「量宽 DC 与绘制 DC 不一致」这两种成因。
int TierOf(int depth) { return depth <= 0 ? 0 : (depth == 1 ? 1 : 2); }

bool wrap_dbg_on()
{
    static const bool on = [] {
        const char* v = std::getenv("SR_TOC_WRAPDBG");
        return v && v[0] == '1';
    }();
    return on;
}

const wxString& EllipsisMark()
{
    static const wxString s = wxString::FromUTF8("\xE2\x80\xA6");
    return s;
}

// Q-43 按词折行：断点优先级 空格 → `-`/`–`/`/` 之后（符号留行尾）→ CJK↔CJK →
// CJK↔拉丁交界 → 词内兜底。避头尾集见下；`——` 可整体前后断、中间禁断。
bool IsCjkCh(wxUniChar c)
{
    const unsigned long u = static_cast<unsigned long>(c.GetValue());
    return (u >= 0x2E80 && u <= 0x9FFF) || (u >= 0xF900 && u <= 0xFAFF) ||
           (u >= 0xFF00 && u <= 0xFFEF);
}

bool NoLineStart(wxUniChar c) // 不能出现在行首（避头）
{
    switch (c.GetValue()) {
    case 0x3001: case 0x3002: case 0x3009: case 0x300B: case 0x300D:
    case 0x300F: case 0x3011: case 0x3015: case 0xFF09: case 0xFF0C:
    case 0xFF0E: case 0xFF1A: case 0xFF1B: case 0xFF01: case 0xFF1F:
    case 0x2026: case 0x2014: case 0xFF5E: case 0x2030: case 0x2103:
    case 0x0025: case 0x002C: case 0x002E: case 0x003B: case 0x003A:
    case 0x0021: case 0x003F: case 0x0029: case 0x005D: case 0x007D:
        return true;
    default:
        return false;
    }
}

bool NoLineEnd(wxUniChar c) // 不能停在行尾（避尾）
{
    switch (c.GetValue()) {
    case 0x3008: case 0x300A: case 0x300C: case 0x300E: case 0x3010:
    case 0x3014: case 0xFF08: case 0xFF3B: case 0x0028: case 0x005B:
    case 0x007B:
        return true;
    default:
        return false;
    }
}

struct WrapSplit {
    wxString first;
    wxString second; // 空 = 一行装得下
    bool cut = false; // 第二行还有装不下的余量
};

// 在 s 里找第一行的断点：返回断点后的字符下标（>=1）。取「装得下的最靠右的
// 高优先级断点」，再做避头尾回退。
size_t BreakPointFor(wxDC& dc, const wxString& s, int room)
{
    size_t fits = 0;
    int w = 0;
    for (size_t i = 0; i < s.length(); ++i) {
        const int cw = dc.GetTextExtent(s[i]).x;
        if (w + cw > room) break;
        w += cw;
        fits = i + 1;
    }
    if (fits >= s.length() || fits == 0) return fits;

    int bestPri = 99;
    size_t best = 0;
    for (size_t p = 1; p <= fits; ++p) {
        const wxUniChar prev = s[p - 1];
        const wxUniChar next = (p < s.length()) ? s[p] : wxUniChar(0);
        int pri = 99;
        if (prev == wxT(' ')) pri = 0;
        else if (prev == wxT('-') || prev == wxUniChar(0x2013) || prev == wxT('/')) pri = 1;
        else if (IsCjkCh(prev) && IsCjkCh(next)) pri = 2;
        else if (IsCjkCh(prev) != IsCjkCh(next)) pri = 3;
        else if (p < s.length()) pri = 4;
        if (pri == 99) continue;
        if (pri < bestPri || (pri == bestPri && p > best)) {
            bestPri = pri;
            best = p;
        }
    }
    if (best == 0) best = fits;

    // 避头尾 + `——` 禁断：向前回退到合法断点。
    while (best > 1) {
        const bool badNext = (best < s.length()) && NoLineStart(s[best]);
        const bool badPrev = NoLineEnd(s[best - 1]);
        const bool dashPair = (best < s.length()) && s[best - 1] == wxUniChar(0x2014) &&
                              s[best] == wxUniChar(0x2014);
        if (!badNext && !badPrev && !dashPair) break;
        --best;
    }
    return best;
}

WrapSplit SplitForWrap(wxDC& dc, const wxString& s, int room)
{
    WrapSplit out;
    if (room <= 0) {
        out.first = s;
        out.cut = !s.empty();
        return out;
    }
    if (dc.GetTextExtent(s).x <= room) {
        out.first = s;
        return out;
    }
    size_t bp = BreakPointFor(dc, s, room);
    if (bp == 0) bp = 1; // 首字符就超宽：按字符强制断，不缩字号
    out.first = s.Left(bp);
    while (!out.first.empty() && out.first.Last() == wxT(' ')) out.first.RemoveLast();
    out.second = s.Mid(bp);
    while (!out.second.empty() && out.second[0] == wxT(' ')) out.second = out.second.Mid(1);
    if (out.second.empty()) out.cut = false;
    else if (dc.GetTextExtent(out.second).x > room) {
        // 超宽余量：能整词下移则整词下移已在断点选择里做；这里按字符兜底截断。
        while (out.second.length() > 1 &&
               dc.GetTextExtent(out.second + EllipsisMark()).x > room)
            out.second.RemoveLast();
        out.second += EllipsisMark();
        out.cut = true;
    }
    return out;
}

constexpr int kExpandDelayMs = 450; // spec §23：悬停 450 ms 才弹静态浮层
constexpr int kExpandMaxLines = 6;  // spec §23：浮层最多 6 行，再多回落到省略号

// v8/v9 目录口径（用户定稿）：**去逐行分割线**、**缩进真实反映层级**（步长递减）、
// **层级靠字号与颜色区分、不靠线**、**全目录零 bold**。
// v9 已翻默认（Captain 2026-12-21 点头）：`SR_TOC_V9=0` 是逃生口，保留一个发布
// 周期，下个周期连同这个函数一起删。
bool env_is(const char* name, const char* value)
{
    const char* v = std::getenv(name);
    return v && std::strcmp(v, value) == 0;
}

bool toc_v9_enabled()
{
    static const bool on = [] {
        const char* env = std::getenv("SR_TOC_V9");
        return !(env && std::strcmp(env, "0") == 0);
    }();
    return on;
}

} // namespace

TocListView::TocListView(wxWindow* parent)
    : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize,
              wxBORDER_NONE | wxWANTS_CHARS)
    , m_caret([this] { Refresh(false); })
{
    SetBackgroundStyle(wxBG_STYLE_PAINT);
    // v7：过滤框的输入承接器（1px 原生编辑框承接 IME，显示仍由本面板自绘）。
    m_sink.Bind(this);
    m_sink.on_change = [this] { OnFilterChanged(); };
    m_sink.on_key = [this](wxKeyEvent& e) { return OnFilterKey(e); };
    // 定时器必须显式给 id：SetOwner 之后 GetId() 仍是 wxID_ANY，按它 bind 会一条都不匹配
    // （实测现象：marquee 的 offset 恒为 0，看起来像"没滚"，其实是事件没到处理器）。
    static constexpr int kHoverTimerId = wxID_HIGHEST + 701;
    m_hoverTimer.SetOwner(this, kHoverTimerId);
    Bind(wxEVT_TIMER, &TocListView::OnHoverTimer, this, kHoverTimerId);
    static constexpr int kAnimTimerId = wxID_HIGHEST + 704;
    m_animTimer.SetOwner(this, kAnimTimerId);
    Bind(wxEVT_TIMER, &TocListView::OnAnimTimer, this, kAnimTimerId);
    Bind(wxEVT_PAINT, &TocListView::OnPaint, this);
    Bind(wxEVT_LEFT_DOWN, &TocListView::OnDown, this);
    Bind(wxEVT_LEFT_UP, &TocListView::OnUp, this);
    Bind(wxEVT_LEFT_DCLICK, &TocListView::OnDClick, this);
    Bind(wxEVT_MOTION, &TocListView::OnMotion, this);
    Bind(wxEVT_LEAVE_WINDOW, &TocListView::OnLeaveWindow, this);
    Bind(wxEVT_MOUSEWHEEL, &TocListView::OnWheel, this);
    Bind(wxEVT_KEY_DOWN, &TocListView::OnKey, this);
    Bind(wxEVT_CONTEXT_MENU, &TocListView::OnContext, this);
    Bind(wxEVT_SIZE, &TocListView::OnSize, this);
}

void TocListView::SetModel(toc_model::Model model)
{
    const auto t0 = std::chrono::steady_clock::now();
    struct Timer {
        std::chrono::steady_clock::time_point t0;
        double* out;
        ~Timer() {
            *out = std::chrono::duration<double, std::milli>(
                       std::chrono::steady_clock::now() - t0).count();
        }
    } timer{t0, &m_lastSetModelMs};
    m_model = std::move(model);
    ++m_modelVersion;   // 章表缓存（Ctrl+G）据此失效
    m_sel = -1;
    m_hover = -1;
    m_top = 0;
    // 换书＝换目录：过滤串属于上一本书，必须清掉（否则新书里沿用旧过滤看起来"目录是空的"）。
    m_filter.clear();
    m_topBeforeFilter = -1;
    m_sink.SetValue(wxString());
    Relayout();
}

void TocListView::Relayout()
{
    ApplyFilterRows();
    m_top = std::clamp(m_top, 0, MaxTop());
    if (m_sel >= 0 && toc_model::row_of_node(m_rows, m_sel) < 0) m_sel = -1;
    if (m_hover >= static_cast<int>(m_rows.size())) m_hover = -1;
    m_truncated.assign(m_rows.size(), false);
    SetExpandedRow(-1);
    m_axisStale = true;
    Refresh(false);
}

// ---- v7：目录内过滤 ---------------------------------------------------------

wxRect TocListView::FilterRect() const
{
    const wxSize sz = GetClientSize();
    const int fieldH = FieldH();
    const int x = PadX();
    const int right = std::max(x + FieldH(), sz.x - std::max(6, static_cast<int>(8 * DpiS())));
    const int y = std::max(2, (ListTop() - fieldH) / 2);
    return wxRect(x, y, std::max(FieldH(), right - x), fieldH);
}

void TocListView::ApplyFilterRows()
{
    if (m_filter.empty()) {
        m_plan = toc_model::FilterPlan{};
        m_lastGroupDepth = 0;
    for (const auto& node : m_model.nodes)
        if (!node.children.empty() && node.depth > m_lastGroupDepth) m_lastGroupDepth = node.depth;
    toc_model::visible_rows(m_model, m_rows);
    RebuildHeights();
    RebuildHeights();
        return;
    }
    m_plan = toc_model::filter_nodes(m_model, m_filter, m_sel);
    toc_model::visible_rows_kept(m_model, m_plan.keep, m_rows);
}

void TocListView::SetFilter(const std::string& query)
{
    if (query == m_filter) return;
    const bool wasFiltered = !m_filter.empty();
    m_filter = query;
    if (m_filter.empty()) {
        // 清空过滤：行序恢复，滚动位置回到过滤开始前（记录只在一次过滤会话内有效）。
        m_plan = toc_model::FilterPlan{};
        m_lastGroupDepth = 0;
    for (const auto& node : m_model.nodes)
        if (!node.children.empty() && node.depth > m_lastGroupDepth) m_lastGroupDepth = node.depth;
    toc_model::visible_rows(m_model, m_rows);
    RebuildHeights();
        m_top = m_topBeforeFilter >= 0 ? m_topBeforeFilter : m_top;
        m_topBeforeFilter = -1;
        m_top = std::clamp(m_top, 0, MaxTop());
    } else {
        if (!wasFiltered) {
            m_topBeforeFilter = m_top;
            m_top = 0;
        }
        ApplyFilterRows();
        // 过滤后先把首个命中滚进视口：判据要求「目标项在列表里可见」。
        int firstMatch = -1;
        for (size_t i = 0; i < m_rows.size(); ++i) {
            const int node = m_rows[i].node;
            if (node >= 0 && node < static_cast<int>(m_model.nodes.size()) &&
                toc_model::find_match(m_model.nodes[static_cast<size_t>(node)].label, m_filter)
                    != std::string::npos) {
                firstMatch = static_cast<int>(i);
                break;
            }
        }
        if (firstMatch >= 0) m_top = std::clamp(firstMatch, 0, MaxTop());
        m_top = std::clamp(m_top, 0, MaxTop());
    }
    m_hover = -1;
    m_expandRow = -1;
    m_truncated.assign(m_rows.size(), false);
    m_axisStale = true;
    Refresh(false);
    UpdateSinkCaret();
}

void TocListView::SetFilterText(const std::string& query)
{
    m_sink.SetValue(uikit::U8(query));
    OnFilterChanged();
}

void TocListView::FocusFilter()
{
    // 承接器前景=背景=面板底色：只保留 1px 字符切片，字形与系统 caret 都不可见。
    m_sink.Style(uikit::Col(theme::current().window_bg), uikit::Col(theme::current().window_bg),
                 uikit::FontPx(design_metrics::kFontControl));
    m_sink.SetInsertion(static_cast<long>(m_sink.Value().length()));
    m_sink.Focus();
    UpdateSinkCaret();
    Refresh(false);
}

bool TocListView::FilterFocused() const
{
    return m_sink.IsFocused();
}

void TocListView::OnFilterChanged()
{
    SetFilter(uikit::ToU8(m_sink.Value()));
}

bool TocListView::OnFilterKey(wxKeyEvent& e)
{
    switch (e.GetKeyCode()) {
    case WXK_ESCAPE:
        // 过滤中 Esc 只清过滤（不关目录面板）：清空后焦点还给列表。
        if (!m_filter.empty()) {
            m_sink.SetValue(wxString());
            SetFilter(std::string());
        }
        SetFocus();
        return true;
    case WXK_DOWN:  MoveSelection(+1, false); return true;
    case WXK_UP:    MoveSelection(-1, false); return true;
    case WXK_RETURN:
    case WXK_NUMPAD_ENTER:
        if (m_sel >= 0 && OnActivate) OnActivate(m_sel);
        return true;
    case WXK_TAB:
        SetFocus();   // 唯一输入位：吞掉 Tab，避免焦点逃逸
        return true;
    default:
        return false;
    }
}

// 1px 承接器摆到自绘光标处（父坐标）：输入法候选框与系统 caret 都跟着这里。
void TocListView::UpdateSinkCaret()
{
    // 未聚焦时不摆承接器（1px 窗口挂在过滤框上只会添乱）。
    if (!m_sink.IsFocused()) {
        m_sink.Hide();
        return;
    }
    const wxRect r = FilterRect();
    wxClientDC dc(this);
    dc.SetFont(uikit::FontPx(design_metrics::kFontControl));
    const wxString val = m_sink.Value();
    const long caret = std::clamp<long>(m_sink.InsertionPoint(), 0,
                                        static_cast<long>(val.length()));
    const int pad = std::max(6, Em() / 2);
    const int shift = CaretShift(dc, r);
    const int x = r.x + pad - shift +
                  dc.GetTextExtent(val.Left(static_cast<size_t>(caret))).x;
    m_sink.ShowAt(wxRect(x - 1, r.y + 2, 1, std::max(8, r.height - 4)));
}

// 放大镜热区：标题行右端 12 DIP 方块（比图标大一圈，点得着）。
// 放大镜：**图标 12 DIP（可见）、热区 20 DIP（命中）**。Fitts 定律下限是 20 DIP，
// 但图标本身不该跟着变大（会抢「目录」标题的视觉），所以两个矩形分开：
// 只放大热区，不改行高、不改列表首行位置。
wxRect TocListView::MagnifierRect() const
{
    const wxSize sz = GetClientSize();
    const int box = std::max(10, static_cast<int>(12 * DpiS()));
    // 右缘到面板右边 = 6 DIP（旧值 8 DIP）；滚动条出现时再让一个条宽。
    const int rightGap = std::max(6, static_cast<int>(6 * DpiS())) + (BarShown() ? BarW() + 2 : 0);
    const int x = std::max(0, sz.x - rightGap - box);
    const int y = std::max(0, (ListTop() - box) / 2);
    return wxRect(x, y, box, box);
}

wxRect TocListView::MagnifierHitRect() const
{
    const wxRect vis = MagnifierRect();
    const int box = std::max(20, static_cast<int>(20 * DpiS()));
    // 热区不许越出标题行（否则会盖到第一行目录）。
    const int h = std::min(box, std::max(0, ListTop()));
    const int y = std::clamp(vis.y + vis.height / 2 - box / 2, 0, std::max(0, ListTop() - h));
    const int x = std::clamp(vis.x + vis.width / 2 - box / 2, 0,
                             std::max(0, GetClientSize().x - box));
    return wxRect(x, y, box, h);
}

// 表头文案（Q-37，spec §23）：书名 → 文件名去扩展名 → 回退本地化「目录」。
// 书名是**数据**不是文案，所以不进 lang 文件；取不到书时（主页/无书）才用 lang 回退。
std::string TocListView::HeaderTitle() const
{
    // 本文件在全局作用域（没有 namespace ui_portable 包裹），g_host 必须写全限定。
    if (ui_portable::g_host.active && ui_portable::g_host.active->book) {
        std::string t = ui_portable::g_host.active->book->get_title();
        if (!t.empty()) return t;
        const std::string path = ui_portable::g_host.active->book->get_book_path();
        if (!path.empty()) {
            const size_t slash = path.find_last_of("/\\");
            std::string base = slash == std::string::npos ? path : path.substr(slash + 1);
            const size_t dot = base.find_last_of('.');
            if (dot != std::string::npos && dot > 0) base = base.substr(0, dot);
            if (!base.empty()) return base;
        }
    }
    return std::string(lang::tr("ui.toc.header"));
}

// 标题行（静态）：左「书名」+右放大镜，无框无底色；与输入态同一行（ListTop 不变）。
void TocListView::DrawHeaderIdle(wxDC& dc)
{
    const theme::ThemeTokens& tk = theme::current();
    // 表头整块先铺底色：FilterH 里含「细线到首行 10」，这一带在行区裁剪之外，
    // 不铺就会出现上一帧的残影（实测：单行目录里残留一个旧的生成编号「1」）。
    dc.SetPen(*wxTRANSPARENT_PEN);
    dc.SetBrush(wxBrush(uikit::Col(tk.window_bg)));
    dc.DrawRectangle(0, 0, GetClientSize().x, ListTop());
    // spec §23：15 / 600 / 行高 21，颜色不降灰度（主文字色）；上 12 / 下 10 / 左右 12。
    // 表头字号取 8 档刻度的 kFontSection（16 DIP）；直接给像素字号。
    wxFont f = GetFont();
    f.SetPixelSize(wxSize(0, design_metrics::kFontSection));
    f.SetWeight(600);
    dc.SetFont(f);
    const wxString title = wxString::FromUTF8(HeaderTitle().c_str());
    const int th = dc.GetCharHeight();
    const int padX = static_cast<int>(std::lround(12 * DpiS()));
    const int top = static_cast<int>(std::lround(12 * DpiS()));
    const int iconRoom = static_cast<int>(std::lround(24 * DpiS()));
    const int room = std::max(10, GetClientSize().x - padX * 2 - iconRoom);
    dc.SetTextForeground(uikit::Col(tk.text_primary));
    const wxString shown = uikit::Ellipsize(dc, title, room);
    m_headerTruncated = (shown != title);
    if (wrap_dbg_on()) {
        std::fprintf(stderr, "hdr: room=%.1f textW=%.1f shownW=%.1f trunc=%d client_w=%.1f%c",
                     static_cast<double>(room), static_cast<double>(dc.GetTextExtent(title).x),
                     static_cast<double>(dc.GetTextExtent(shown).x), m_headerTruncated ? 1 : 0,
                     static_cast<double>(GetClientSize().x), 10);
        std::fflush(stderr);
    }
    dc.DrawText(shown, padX, top);
    // 结构发丝线（决策表 `toc_hairline`）：表头下 1 根，**1 整像素矩形**而不是 DrawLine
    // （1 DIP 线在 100% 会整条消失或半灰），满宽无圆角，实色不做运行期 α，
    // 且只画在 window_bg 上（表头永远是 window_bg）。ListTop − hairY 恒为 12。
    dc.SetPen(*wxTRANSPARENT_PEN);
    dc.SetBrush(wxBrush(uikit::Col(tk.rule_hairline)));
    const int hairY = HeaderHairlineY();
    dc.DrawRectangle(0, hairY, GetClientSize().x, 1);

    // 放大镜：一个细圈 + 一根手柄，用弱色档，和目录副信息同一个系统。
    const wxRect mr = MagnifierRect();
    const int cx = mr.x + mr.width / 2 - 1;
    const int cy = mr.y + mr.height / 2 - 1;
    const int rad = std::max(2, std::min(mr.width, mr.height) / 2 - 2);
    dc.SetPen(wxPen(uikit::Col(tk.text_muted), 1));
    dc.SetBrush(*wxTRANSPARENT_BRUSH);
    dc.DrawCircle(cx - 1, cy - 1, rad);
    dc.SetPen(wxPen(uikit::Col(tk.text_muted), 1));
    dc.DrawLine(cx + rad - 2, cy + rad - 2, cx + rad + 1, cy + rad + 1);
}

void TocListView::DrawFilterBar(wxDC& dc)
{
    const theme::ThemeTokens& tk = theme::current();
    if (HeaderIdle()) {
        DrawHeaderIdle(dc);
        return;
    }
    const wxRect r = FilterRect();
    const bool focus = FilterFocused();
    // 输入态：**四边框与底色全邻取消**，只在行下沿留一条发丝线，
    // 它与目录列表同为「去线去框」语言，不再像一个表单控件。

    const wxFont f = uikit::FontPx(design_metrics::kFontControl);
    dc.SetFont(f);
    const int pad = std::max(6, Em() / 2);
    const wxString val = m_sink.Value();
    const wxString hint = wxString::FromUTF8(std::string(lang::tr("ui.toc.filter_hint")).c_str());

    // 右侧计数：过滤中显示命中条数（"K" 而非 "K/N"，栏宽有限）。
    wxString count;
    if (!m_filter.empty()) {
        count = wxString::Format(
            wxString::FromUTF8(std::string(lang::tr("ui.toc.filter_count")).c_str()),
            m_plan.matches);
    }
    const int countW = count.empty() ? 0 : dc.GetTextExtent(count).x + pad;
    const int textLeft = r.x + pad;
    const int textRight = std::max(textLeft, r.GetRight() - (countW > 0 ? countW : pad));
    const int textY = r.y + (r.height - dc.GetCharHeight()) / 2;

    const int shift = CaretShift(dc, r);
    dc.SetClippingRegion(textLeft, r.y + 1, std::max(0, textRight - textLeft), r.height - 2);
    dc.SetTextForeground(uikit::Col(val.empty() ? tk.text_muted : tk.text_primary));
    dc.DrawText(val.empty() ? hint : val, textLeft - shift, textY);
    dc.DestroyClippingRegion();

    // 光标 / 输入法组字串（聚焦才画）。
    m_caret.SetActive(focus);
    if (focus) {
        const long caret = std::clamp<long>(m_sink.InsertionPoint(), 0,
                                           static_cast<long>(val.length()));
        const wxString preedit = m_sink.Preedit();
        const int caretX = textLeft - shift +
                           dc.GetTextExtent(val.Left(static_cast<size_t>(caret))).x;
        if (!preedit.empty()) {
            int preeditCaretX = caretX;
            {
                uikit::Canvas cv(dc);
                uikit::DrawPreedit(cv, caretX, textY, preedit, f,
                                   uikit::Col(tk.text_primary), uikit::Col(tk.accent));
                preeditCaretX += uikit::PreeditCaretOffset(cv, preedit, m_sink.PreeditCaret(), f);
            }
            dc.SetPen(wxPen(uikit::Col(tk.text_primary), 1));
            dc.DrawLine(preeditCaretX, r.y + 3, preeditCaretX, r.GetBottom() - 3);
            m_caret.Kick();
        } else {
            // 光标闪烁只在位置/内容变化时重置，避免每帧都重绘整栏。
            const wxString key = val + wxT("\n") + wxString::Format(wxT("%ld"), caret);
            if (key != m_caretKey) {
                m_caretKey = key;
                m_caret.Kick();
            }
            if (m_caret.Visible()) {
                dc.SetPen(wxPen(uikit::Col(tk.text_primary), 1));
                dc.DrawLine(caretX, r.y + 3, caretX, r.GetBottom() - 3);
            }
        }
    }

    if (!count.empty()) {
        dc.SetTextForeground(uikit::Col(tk.text_muted));
        dc.DrawText(count, r.GetRight() - countW + pad / 2, textY);
    }

    // 行下沿发丝线：输入态用弱色（告诉你「这一行可以打字」），
    // 过滤生效后换成 accent（提示「这份列表是过滤后的」）。始终只有下沿，没有四边框。
    {
        const int lineY = r.y + r.height + std::max(1, static_cast<int>(2 * DpiS()));
        dc.SetPen(wxPen(uikit::Col(m_filter.empty() ? tk.border : tk.accent), 1));
        dc.DrawLine(0, lineY, GetClientSize().x, lineY);
    }
}

int TocListView::CaretShift(wxDC& dc, const wxRect& r) const
{
    const wxString val = m_sink.Value();
    if (val.empty() || !m_sink.IsFocused()) return 0;
    const int pad = std::max(6, Em() / 2);
    const long caret = std::clamp<long>(m_sink.InsertionPoint(), 0,
                                        static_cast<long>(val.length()));
    const int prefixW = dc.GetTextExtent(val.Left(static_cast<size_t>(caret))).x;
    const int room = std::max(0, r.width - pad * 2);
    return prefixW > room ? prefixW - room : 0;
}

int TocListView::Em() const
{
    // 与 SdlCompat 的字体口径一致：有像素字号用像素字号，否则 pt × 96/72。
    const wxFont f = GetFont();
    const int px = f.GetPixelSize().y;
    const int em = px > 0 ? px : static_cast<int>(f.GetFractionalPointSize() * 96.0 / 72.0 + 0.5);
    return std::max(11, em);
}

// 全书一条轴：编号右对齐到同一条轴线，标题从轴线右侧固定间距起排。
// 轴的位置只由「目录里最深的编号」和侧栏宽决定，与层级、具体行、展开态无关，
// 所以任意层级的编号右边缘与标题左边缘各自成一条直线。深层编号放不下完整形式时
// 按 pick_number_form 降段显示（完整路径由悬浮展开给出）。
void TocListView::RebuildAxis(wxDC&)
{
    // v6 变体 1（单列列表式）：没有编号列，标题从左边距起排；编号并入标题行，
    // 页码右对齐到侧栏右内边距处。轴只剩「标题起点」一个量。
    m_axisStale = false;
    m_axis = ColumnAxis{};
    m_axis.column_width = 0;
    m_axis.number_end = PadX();
    m_axis.title_x = PadX();
}

// ---- 悬浮原位展开 ----------------------------------------------------------
void TocListView::SetExpandedRow(int row)
{
    if (m_expandRow == row) return;
    m_expandRow = row;
    if (row >= 0) m_hoverTimer.Stop();
    if (row < 0) {
        if (m_tip.Visible()) ++m_tipHides;
        m_tip.Hide();
        HideTipOverlay();   // 画在画布上的浮层同样必须收起，不能留到正文重绘时又冒出来
    } else {
        ShowHoverTip(row);
    }
    Refresh(false);
}

bool TocListView::TipVisible() const { return m_tipOverlayActive && m_tipPaintCount > 0; }

int TocListView::RowPaintX(int row) const
{
    return (row >= 0 && row < static_cast<int>(m_paintX.size())) ? m_paintX[static_cast<size_t>(row)] : -1;
}

int TocListView::RowPaintDepth(int row) const
{
    return (row >= 0 && row < static_cast<int>(m_paintDepth.size())) ? m_paintDepth[static_cast<size_t>(row)] : -1;
}

std::string TocListView::RowPaintLabel(int row) const
{
    return (row >= 0 && row < static_cast<int>(m_paintLabel.size())) ? m_paintLabel[static_cast<size_t>(row)] : std::string();
}

wxRect TocListView::TipScreenRectForProbe() const
{
    return m_tipOverlayActive ? wxRect(ClientToScreen(m_tipOverlayRect.GetTopLeft()),
                                        m_tipOverlayRect.GetSize())
                              : m_tip.ScreenRect();
}

void TocListView::HideTipOverlay()
{
    if (!m_tipOverlayActive) return;
    m_tipOverlayActive = false;
    m_tipPaintCount = 0;
    wxWindow* w = this;
    while (w && w->GetParent()) w = w->GetParent();
    if (w) w->Refresh(false);
}

// 画布叠加层：与 Toast 同一套——实心底 + 1px border，不建窗口、不吃事件。
// 坐标：目录面板的客户区原点对应到画布客户区的偏移，由调用方给。
void TocListView::PaintTipOverlay(wxDC& dc, const wxPoint& offset)
{
    if (!m_tipOverlayActive || m_tipOverlayLines.empty()) return;
    const theme::ThemeTokens& tk = theme::current();
    wxRect r = m_tipOverlayRect;
    r.x += offset.x;
    r.y += offset.y;
    dc.SetPen(wxPen(col(tk.border), 1));
    dc.SetBrush(wxBrush(col(tk.window_bg)));
    dc.DrawRectangle(r);
    dc.SetFont(m_tipOverlayFont);
    dc.SetTextForeground(m_tipOverlayInk);
    int ty = r.y + m_tipOverlayPad;
    for (const wxString& ln : m_tipOverlayLines) {
        dc.DrawText(ln, r.x + m_tipOverlayPad, ty);
        ty += m_tipOverlayLineH;
    }
    ++m_tipPaintCount;
}

// 键盘导航同样揭示全名（WCAG 2.2.2 不要求非悬停手段；Material/Primer 都把「聚焦」
// 算作揭示触发器）。只有真被截断的行才弹，不裁断的行不加干扰。
void TocListView::RevealFocusedTitle()
{
    if (m_sel < 0 || m_sel >= static_cast<int>(m_truncated.size()) ||
        !m_truncated[static_cast<size_t>(m_sel)]) {
        m_tip.Hide();
        return;
    }
    ShowHoverTip(m_sel);
}

int TocListView::FirstTruncatedRow() const
{
    const int end = VisibleEnd();
    for (int row = m_top; row < end; ++row)
        if (row < static_cast<int>(m_truncated.size()) && m_truncated[static_cast<size_t>(row)]) return row;
    return -1;
}

std::vector<int> TocListView::TruncatedRows(int maxRows) const
{
    std::vector<int> out;
    const int end = VisibleEnd();
    for (int row = m_top; row < end && static_cast<int>(out.size()) < maxRows; ++row)
        if (row < static_cast<int>(m_truncated.size()) && m_truncated[static_cast<size_t>(row)])
            out.push_back(row);
    return out;
}

void TocListView::HoverRowForProbe(int row)
{
    m_hover = (row >= 0 && row < static_cast<int>(m_rows.size())) ? row : -1;
    SetExpandedRow(-1);
    Refresh(false);
}

void TocListView::SelectRow(int row)
{
    if (row < 0 || row >= static_cast<int>(m_rows.size())) return;
    const int node = m_rows[static_cast<size_t>(row)].node;
    if (node < 0) return;
    m_sel = node;
    StartSelAnim(node);
    SetExpandedRow(row);
}


// 悬浮全名覆盖窗：单行横向延伸，栏内只盖本行；宽度 = 标题实测宽 + 左右各 8px，
// 下限 = 栏内行宽（短标题也不比行短），上限不设（伸到文字结束就停，不许拖尾空白）。
void TocListView::ShowHoverTip(int row)
{
    if (row < 0 || row >= static_cast<int>(m_rows.size())) { m_tip.Hide(); return; }
    const toc_model::Row& r = m_rows[static_cast<size_t>(row)];
    if (r.node < 0 || r.node >= static_cast<int>(m_model.nodes.size())) { m_tip.Hide(); return; }
    const toc_model::Node& n = m_model.nodes[static_cast<size_t>(r.node)];
    // 字体口径必须与 OnPaint 的行字体一致（同一份 GetFont 派生），否则实测宽与绘制宽不符。
    const bool group = !n.children.empty() && r.depth == 0;
    wxFont font = GetFont();
    const bool v9 = toc_v9_enabled();
    if (v9) {
        // 浮层字体必须与所属行**完全一致**（同 RowFont）：过去用面板基础字体，
        // 弹出来的带子字号与墨色都比那一行差一档。
        font = RowFont(r.depth);
    } else if (group) {
        font.SetPixelSize(wxSize(0, std::max(9, static_cast<int>(Em() * 0.85 + 0.5))));
        font.MakeBold();
    } else if (r.node == m_sel) {
        font.MakeBold();
    }
    const auto& ink = group  ? theme::current().text_muted
                      : n.note ? theme::current().text_secondary
                      : (r.depth >= 2 ? theme::current().text_secondary
                                      : theme::current().text_primary);
    const bool tipV9 = toc_v9_enabled();
    const theme::ThemeTokens& tk = theme::current();
    // band 高度：栏内 = 行高；越栏段按正文行距网格取整，被遮的正文行整行隐身。
    int bandH = RowHeightAt(row);
    if (m_bodyLinePx > 0) bandH = ((bandH + m_bodyLinePx - 1) / m_bodyLinePx) * m_bodyLinePx;
    const int minW = std::max(8, GetClientSize().x - PadX());
    // 浮层贴到面板**右外侧**：与该行同高，但不压任何目录行（旧值从 PadX 起画，即盖在行上）。
    const wxPoint anchor =
        ClientToScreen(wxPoint(GetClientSize().x + 24, RowTopOf(row)));
    ++m_tipShows;    // 不再建顶层浮窗（本构建下 Show() 后 IsShown() 恒 false）：只记下“要画什么、画在哪”，
    // 由画布 paint 末尾叠在正文之上，不创建窗口也就不吃事件。
    wxClientDC dc(this);
    dc.SetFont(font);
    const int padX = std::max(8, static_cast<int>(8 * DpiS()));
    // 宽度上限 = min(完整标题所需, 窗口宽 − 32 DIP)：不论标题多长都不能盖到半屏。
    int winW = 0;
    {
        wxWindow* w = this;
        while (w && w->GetParent()) w = w->GetParent();
        if (w) winW = static_cast<int>(std::lround(w->GetClientSize().x / DpiS()));
    }
    // 决策表 `toc_popup_size`：最宽 320 DIP、最多 6 行、**按词折行**（「不能两行」只约束
    // 列表行，浮层里必须能读全）。宽度再被窗口宽 − 32 夹一次，永不盖到半屏。
    const int capW = std::max(120, winW > 0 ? winW - 32 : 0);
    const int maxBoxW = std::min(static_cast<int>(std::lround(320 * DpiS())),
                                 static_cast<int>(std::lround(capW * DpiS())));
    const int pad = std::max(8, static_cast<int>(std::lround(8 * DpiS())));
    const wxString full = wxString::FromUTF8(n.label.c_str());
    const int lineH = std::max(1, dc.GetCharHeight() + static_cast<int>(std::lround(2 * DpiS())));
    const int textRoom = std::max(40, maxBoxW - 2 * pad);
    std::vector<wxString> lines;
    {
        wxString rest = full;
        while (!rest.empty() && static_cast<int>(lines.size()) < kExpandMaxLines) {
            if (dc.GetTextExtent(rest).x <= textRoom) { lines.push_back(rest); break; }
            const size_t bp = BreakPointFor(dc, rest, textRoom);
            if (bp == 0) break;
            lines.push_back(rest.Left(bp));
            rest = rest.Mid(bp);
            while (!rest.empty() && rest[0] == wxT(' ')) rest = rest.Mid(1);
        }
        if (!rest.empty()) {
            // 超过 6 行：末行收口 + 省略号（不缩字号、不裁字）。
            if (lines.empty()) lines.push_back(rest);
            wxString& last = lines.back();
            while (last.length() > 1 &&
                   dc.GetTextExtent(last + EllipsisMark()).x > textRoom)
                last.RemoveLast();
            last += EllipsisMark();
        }
    }
    int boxW = 0;
    for (const wxString& ln : lines) boxW = std::max(boxW, dc.GetTextExtent(ln).x);
    boxW = std::min(maxBoxW, boxW + 2 * pad);
    const int boxH = static_cast<int>(lines.size()) * lineH + 2 * pad;
    m_tipOverlayLines = lines;
    m_tipOverlayLineH = lineH;
    m_tipOverlayPad = pad;
    m_tipOverlayFont = font;
    m_tipOverlayInk = tipV9 ? DepthInk(tk, TierOf(r.depth)) : col(ink);
    m_tipOverlayText = full.utf8_string();
    m_tipOverlayRect = wxRect(GetClientSize().x + std::max(12, static_cast<int>(16 * DpiS())),
                             RowTopOf(row), boxW, boxH);
    m_tipOverlayActive = true;
    m_tipPaintCount = 0;
    (void)bandH; (void)minW; (void)anchor;
    // 整个顶层窗重画：叠加层画在画布上，只刷新目录栏画不出来。
    {
        wxWindow* w = this;
        while (w && w->GetParent()) w = w->GetParent();
        if (w) w->Refresh(false);
    }
}

// 取证合成图：行区从控件原位 Blit（本机桌面抓图不可用），右侧补正文底色，
// 再把覆盖窗按其真实几何画上去——「文字结束后 8px 收口」在图上可见。
//
// 尺子：位图按设备像素分配 + DC 同倍率绘制（同 SettingsWindow::render_page_png）。
// 之前按 DIP 分配位图却把设备像素的行区直接拷进去，合成图里行区被放大 1/scale，
// 量出来的 gap 是两把尺子的差，不是产品的问题。
bool TocListView::SaveHoverProbe(const std::string& path, std::string* diag)
{
    const wxSize panel = GetClientSize();
    if (panel.x <= 0 || panel.y <= 0) return false;
    const wxRect sr = m_tip.ScreenRect();
    if (!m_tip.Visible() || sr.width <= 0) {
        if (diag) *diag = "no_band";
        return false;
    }

    const wxPoint origin = ClientToScreen(wxPoint(0, 0));
    const wxPoint at = sr.GetTopLeft() - origin;   // 覆盖窗左上角（控件内 DIP 坐标）
    const int canvasW = std::max(panel.x, at.x + sr.width + 16);
    const double scale = plat::ui_scale_factor() > 0 ? plat::ui_scale_factor() : 1.0;
    const int devW = static_cast<int>(std::lround(canvasW * scale));
    const int devH = static_cast<int>(std::lround(panel.y * scale));
    wxBitmap bmp(devW, devH, 24);
    {
        wxMemoryDC mem;
        mem.SelectObject(bmp);
        mem.SetContentScale(scale);
        for (int i = 0; i < 3; ++i) {
            Refresh(false);
            Update();
            wxTheApp->Yield(true);
            wxMilliSleep(20);
        }
        wxClientDC cdc(this);
        mem.Blit(0, 0, panel.x, panel.y, &cdc, 0, 0);
        if (canvasW > panel.x) {
            const Color4F& bg = theme::current().content_bg;
            mem.SetPen(*wxTRANSPARENT_PEN);
            mem.SetBrush(wxBrush(wxColour(static_cast<unsigned char>(std::clamp(bg.r, 0.0f, 1.0f) * 255.0f),
                                         static_cast<unsigned char>(std::clamp(bg.g, 0.0f, 1.0f) * 255.0f),
                                         static_cast<unsigned char>(std::clamp(bg.b, 0.0f, 1.0f) * 255.0f))));
            mem.DrawRectangle(panel.x, 0, canvasW - panel.x, panel.y);
        }
        mem.SelectObject(wxNullBitmap);
    }

    const theme::ThemeTokens& tk = theme::current();
    const int padLeft = m_tip.PadPx();
    const int textX = at.x + padLeft;
    const wxString text = m_tip.Text();
    int textW = 0;
    int charH = 0;
    int textY = at.y;
    {
        wxMemoryDC mem;
        mem.SelectObject(bmp);
        mem.SetContentScale(scale);
        mem.SetFont(m_tip.Font());
        textW = mem.GetTextExtent(text).x;
        charH = mem.GetCharHeight();
        textY = at.y + (sr.height - charH) / 2;
        // 合成 band：与 TocHoverTip::paint 同口径（左内边距 8、垂直居中、右下各 1px 发丝线）。
        mem.SetPen(*wxTRANSPARENT_PEN);
        mem.SetBrush(wxBrush(col(tk.window_bg)));
        mem.DrawRectangle(at.x, at.y, sr.width, sr.height);
        mem.SetTextForeground(col(tk.text_primary));
        mem.DrawText(text, textX, textY);
        mem.SetPen(wxPen(col(tk.border), 1));
        mem.DrawLine(at.x + sr.width - 1, at.y, at.x + sr.width - 1, at.y + sr.height - 1);
        mem.DrawLine(at.x, at.y + sr.height - 1, at.x + sr.width - 1, at.y + sr.height - 1);
        mem.SelectObject(wxNullBitmap);
    }

    // 判据 1：宽度 = 文字实测宽 + 左右各 8px；下限是栏内行宽。两条分支都必须能走到：
    //   文字驱动（文字+16 > 行宽）→ 右缘只差 8~9px，不许拖尾；
    //   行宽驱动（短标题）→ band 恰好等于行宽，右缘到文字的距离是栏自身留白。

    // 判据 3：覆盖区内除 band 自身文字外不得有残留墨迹（发丝线内缩 2px 排除）。
    const wxImage img = bmp.ConvertToImage();
    const unsigned char* px = img.GetData();
    const int iw = img.GetWidth();
    const int ih = img.GetHeight();
    const int bgR = col(tk.window_bg).Red();
    const int bgG = col(tk.window_bg).Green();
    const int bgB = col(tk.window_bg).Blue();
    int stray = 0;
    int textInk = 0;
    int inkRightDev = -1;   // band 内最右墨迹的**设备**列（发丝线内缩后），判「文字结束后 8px」用
    const int scanX0 = static_cast<int>(std::lround((at.x + 2) * scale));
    const int scanX1 = static_cast<int>(std::lround((at.x + sr.width - 2) * scale));
    const int scanY0 = static_cast<int>(std::lround((at.y + 2) * scale));
    const int scanY1 = static_cast<int>(std::lround((at.y + sr.height - 2) * scale));
    const int inkX0 = static_cast<int>(std::lround((textX - 2) * scale));
    const int inkX1 = static_cast<int>(std::lround((textX + textW + 2) * scale));
    const int inkY0 = static_cast<int>(std::lround((textY - 2) * scale));
    const int inkY1 = static_cast<int>(std::lround((textY + charH + 2) * scale));
    for (int y = std::max(0, scanY0); y < std::min(ih, scanY1); ++y) {
        for (int x = std::max(0, scanX0); x < std::min(iw, scanX1); ++x) {
            const unsigned char* p = px + (static_cast<size_t>(y) * static_cast<size_t>(iw) +
                                           static_cast<size_t>(x)) * 3;
            const bool offBg = std::abs(static_cast<int>(p[0]) - bgR) > 24 ||
                               std::abs(static_cast<int>(p[1]) - bgG) > 24 ||
                               std::abs(static_cast<int>(p[2]) - bgB) > 24;
            if (!offBg) continue;
            if (x > inkRightDev) inkRightDev = x;
            if (x >= inkX0 && x < inkX1 && y >= inkY0 && y < inkY1) ++textInk;
            else ++stray;
        }
    }

    // 判据 1（墨迹口径）：宽度 = 文字墨迹宽 + 左右各 8px；下限是栏内行宽。两条分支都必须能走到：
    //   文字驱动（墨迹+16 > 行宽）→ 右缘差值必须 8~9px，不许拖尾；
    //   行宽驱动（短标题）→ band 恰好等于行宽，右缘到墨迹的距离是栏自身留白。
    // 用墨迹而不是排版推进：全角标点的字身比推进窄半个字，按推进会漏掉那段空白。
    const int floorW = std::max(8, panel.x - PadX());
    const int inkRightDip = inkRightDev >= 0 ? static_cast<int>(std::lround(inkRightDev / scale)) : (textX + textW - 1);
    const int gap = (at.x + sr.width) - (inkRightDip + 1);
    const bool textDriven = m_tip.TextWidth() + padLeft * 2 > floorW;
    const bool gapOk = textDriven ? (gap >= 8 && gap <= 9) : (sr.width == floorW && gap >= 8);
    // 判据 2：band 的实测宽度必须等于请求宽（否则合成图画的不是真覆盖窗）。
    const bool sizeOk = m_tip.RequestedW() == sr.width && m_tip.FrameClientW() == sr.width;
    // 判据 2b：band 绝不超过「屏宽 − 左右各 8px」——超一屏的标题必须收口 + 省略号，不许甩到屏幕外。
    const wxRect screenRect = wxDisplay(wxDisplay().GetFromPoint(sr.GetTopLeft())).GetGeometry();
    const int screenMaxW = screenRect.width > 0 ? screenRect.width - 16 : sr.width;
    const bool widthLimOk = sr.width <= screenMaxW;

    if (diag) {
        *diag = std::string("gap=") + std::to_string(gap) + (gapOk ? " PASS" : " FAIL") +
                " branch=" + (textDriven ? "text" : "floor") + " band=" +
                std::to_string(sr.width) + "x" + std::to_string(sr.height) + " floor_w=" +
                std::to_string(floorW) + " text_adv=" + std::to_string(m_tip.TextAdvanceW()) +
                " text_ink_w=" + std::to_string(textW) + " char_h=" +
                std::to_string(charH) + " req_w=" + std::to_string(m_tip.RequestedW()) +
                " frame_cw=" + std::to_string(m_tip.FrameClientW()) + " size=" +
                (sizeOk ? "ok" : "MISMATCH") + " clipped=" + (m_tip.Clipped() ? "1" : "0") +
                " tip_len=" + std::to_string(m_tip.Text().length()) + " tip_tail=" + [&] {
                    char buf[24];
                    const wxString& t = m_tip.Text();
                    const size_t n = t.length();
                    const unsigned int a = n >= 2 ? static_cast<unsigned int>(t[n - 2]) : 0u;
                    const unsigned int b = n >= 1 ? static_cast<unsigned int>(t[n - 1]) : 0u;
                    std::snprintf(buf, sizeof(buf), "%04X_%04X", a, b);
                    return std::string(buf);
                }() +
                " screen_w=" + std::to_string(screenRect.width) + " width_lim=" +
                (widthLimOk ? "ok" : "OVER") + " scale=" + std::to_string(scale) +
                " at=" + std::to_string(at.x) + "," + std::to_string(at.y) + " stray_px=" +
                std::to_string(stray) + " text_ink=" + std::to_string(textInk);
    }
    const bool saved = bmp.SaveFile(wxString::FromUTF8(path.c_str()), wxBITMAP_TYPE_PNG);
    return saved && gapOk && sizeOk && widthLimOk && stray == 0 && textInk > 0;
}

int TocListView::RowOfNode(int node) const
{
    if (node < 0) return -1;
    for (size_t i = 0; i < m_rows.size(); ++i)
        if (m_rows[i].node == node) return static_cast<int>(i);
    return -1;
}

void TocListView::StartSelAnim(int node)
{
    m_animStartMs = 0;
    m_animNode = -1;
    if (node < 0) return;
    if (plat::ui_reduce_motion()) return;
    if (const char* v = std::getenv("SR_REDUCE_MOTION"); v && v[0] == '1') return;
    m_animNode = node;
    m_animStartMs = TipNowMs();
    m_animTimer.Start(16);
}

void TocListView::OnAnimTimer(wxTimerEvent&)
{
    const int row = RowOfNode(m_animNode);
    if (m_animStartMs == 0 || TipNowMs() - m_animStartMs >= 90) {
        m_animTimer.Stop();
        m_animStartMs = 0;          // 结束帧强制置终值
        m_animNode = -1;
    }
    if (row >= 0) {
        const wxRect band(0, RowTopOf(row), GetClientSize().x, RowHeightAt(row));
        Refresh(false, &band);
        return;
    }
    Refresh(false);
}

long long TocListView::TipNowMs()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

int TocListView::TipDwellMs() const
{
    // 决策表 `toc_popup_dwell_ms`：同会话首次 400 ms；此后（含隐藏后 500 ms 内重入）0 ms。
    constexpr int kFirstMs = 400;
    return m_tipEverShown ? 0 : kFirstMs;
}

void TocListView::OnHoverTimer(wxTimerEvent&)
{
    // 只有真的被截断才展开：完整标签原样可读，浮层只会碍事。
    if (m_hover >= 0 && m_hover < static_cast<int>(m_truncated.size()) &&
        m_truncated[static_cast<size_t>(m_hover)])
    {
        SetExpandedRow(m_hover);
        m_tipEverShown = true;
    } else {
        m_tip.Hide();
        HideTipOverlay();
        m_tipHiddenAtMs = TipNowMs();
    }
    Refresh(false);
}

// 按可用宽贪心断行（CJK 逐字断，拉丁遇空格不只把空格挤到行首）；超出行数上限时
// 最后一行尾部省略。只服务悬挂展开，输入是单条标签，逐字测量由测量缓存兜住。
std::vector<wxString> TocListView::WrapLabel(wxDC& dc, const wxString& text, int maxW,
                                             int maxLines) const
{
    std::vector<wxString> lines;
    if (text.empty() || maxW <= 0 || maxLines <= 0) return lines;
    wxString line;
    for (size_t i = 0; i < text.length(); ++i) {
        const wxUniChar ch = text[i];
        if (!line.empty() && dc.GetTextExtent(line + ch).x > maxW) {
            if (static_cast<int>(lines.size()) + 1 >= maxLines) {
                wxString last = line;
                while (last.length() > 1 && dc.GetTextExtent(last + wxT("…")).x > maxW)
                    last.RemoveLast();
                lines.push_back(last + wxT("…"));
                return lines;
            }
            lines.push_back(line);
            line.clear();
            if (ch == wxUniChar(L' ')) continue;   // 断行后不留行首空格
        }
        line += ch;
    }
    if (!line.empty()) lines.push_back(line);
    return lines;
}


int TocListView::RowHeight(RowKind kind) const
{
    // spec §12：行高只分两档 —— L1 卷 34、L2–L4 30。
    // （旧口径是全表同一个 2.0em：行高不承载层级；现在层级由字号/字重/灰度与
    //  52 宽编号列表达，行高回到「L1 是组头、其余是行」的两档。）
    const double px = (kind == RowKind::Volume) ? 34.0 : 30.0;
    return std::max(20, static_cast<int>(std::lround(px * DpiS())));
}

// 行上距阶梯（DIP）：L1–L5 = 14 / 10 / 5 / 3 / 2（Q-32 任务态答案，Gemini 2026-12-23）。
// 首行按本层取值（表头细线下方因此得 14，不再是 0）。放进累积高度前缀和，
// 滚动/过滤自动正确。
int TocListView::RowTopGapAt(int row) const
{
    if (row < 0 || row >= static_cast<int>(m_rows.size())) return 0;
    // 「细线到首行 10」由表头高度承担（见 FilterH/HeaderHairlineY），这里只管层间上距。
    // 决策表 `toc_gap_func`（转场模型）：
    //   首行 = 10（表头下，硬编码，否则首行吃掉 T1 的 12）
    //   同级 = 12 / 8 / 4（T1/T2/T3，按 tier 取值）
    //   深入 = 4            回退 = 16 / 12 / 8（按本行 tier）
    // 节距校验：T1 24+12=36、T2 20+8=28、T3 20+4=24。
    static constexpr int kSame[3] = { 12, 8, 4 };
    static constexpr int kBack[3] = { 16, 12, 8 };
    const int depth = m_rows[static_cast<size_t>(row)].depth;
    const int tier = TierOf(depth);
    if (row == 0) return static_cast<int>(std::lround(12 * DpiS()));   // 表头下 12（封版：清掉非梯级值）
    const int prev = m_rows[static_cast<size_t>(row - 1)].depth;
    int gap = kSame[tier];
    if (depth > prev) gap = 4;                      // 深入
    else if (depth < prev) gap = kBack[tier];       // 回退（跨组）
    return static_cast<int>(std::lround(gap * DpiS()));
}

// 层级字号阶梯（spec §12）：L1 13 SemiBold / L2 12 Medium / L3 12 Regular /
// L4+ 11.5 Regular。11.5 在 100% 缩放下量化到 12（与 L3 同尺寸），L4 靠 ink3 区分。
wxFont TocListView::RowFont(int depth) const
{
    // Q-32（Gemini 2026-12-23）：层级黏连靠「字号 + 字重」一起拉开——
    // 字号 13 / 12.5 / 11.5 / 10.5 / 10 px，字重 600 / 550 / 400 / 400 / 400
    // （单位是 GetPixelSize 的像素字号，与 spec 的 DIP 口径一致，不再二次换算）。
    // 任务态答案（Gemini 2026-12-23 11:0x，推翻对话态那版）：字号 14 / 13 / 12 / 11 / 11。
    // L4 与 L5 同尺寸——它明确否决 9 px：中文在 100% 缩放下糊成色块，且「L4/L5 拉 1 px」
    // 的收益低于损失；这两级改由灰度 + 上距（3 vs 2）区分。
    // 决策表 C 组（toc_font_dip）：**13 DIP 统一**，层级只靠字重 + 灰度 + 上距。
    // 数组按 tier 收敛成 3 项（depth0 / depth1 / depth≥2），4/5 两档已随「5 档假层级」删除。
    static constexpr double kPx[3] = { 13.0, 13.0, 13.0 };
    // 字重只能落在 400 / 700(粗) 两档：绘制路径把字重压成布尔粗体
    // （`src/Platform/SdlCompat/SdlCompatDraw.cpp:60` `bold = weight >= 600`，
    //  fontconfig 只请求 FC_WEIGHT_BOLD/REGULAR：`src/Render/SdlFont.cpp:240`），
    // 所以 550 与 400 完全同一个字面——不可达。L1/L2 真正分层靠字号 14 vs 13、
    // 灰度 #171717 vs #262626；字重按任务态取 600/600/400/400/400。
    static constexpr int kWeight[3] = { 600, 400, 400 };
    const int lvl = TierOf(depth);
    const double px = kPx[lvl];
    const int weight = kWeight[lvl];
    wxFont f = GetFont();
    f.SetPixelSize(wxSize(0, std::max(design_metrics::kFontBody, static_cast<int>(std::lround(px * DpiS())))));
    f.SetWeight(weight);
    return f;
}

// C19（用户 08:01「目录前面的这些自己家的数字是不必要的，白白浪费了空间」）：
// 前置编号整列取消，68 列宽 + 7 间距共 75 DIP 全部还给标题。
// 层级只剩四个杠杆：字号、字重、灰度、上距（C3：不缩进）。
// Gemini 2026-12-23：去掉编号后标题直接压左内边距（10）显得贴边，标题列改 12 DIP，
// 给正文区一个视觉左边界；底块同时放宽到 6..214，标题在块内左右各留 6。
int TocListView::TitleColX() const { return static_cast<int>(std::lround(12 * DpiS())); }

// v9 垂直节奏只有行高一个值（2.0em = 24 DIP），**不设组间留白**：
// 220 DIP 的窄栏里任何额外间隔都会读成视觉断档（用户原话「那么大的间隔不好看」）。
// 分组只靠颜色阶梯 + 缩进表达。

// 指示器画盒：固定它在右侧折叠列内水平居中、行内垂直居中（8x8 DIP）。
// 两个状态共用同一个画盒：只换形状（▸ 5x8 / ▾ 8x5），开合不会抽动文字也不会换基线。
wxRect TocListView::TriSlot(int row) const
{
    const int box = TriBoxW();
    const int x = TriColLeft() + std::max(0, (TriZoneW() - box) / 2);
    const int y = RowTopOf(row) + (RowHeightAt(row) - box) / 2;
    return wxRect(x, y, box, box);
}

wxColour TocListView::TriInk(const theme::ThemeTokens& tk) const
{
    // 指示器固定 55%：不跟层级色一起淡下去（L4 的 40% 已经偏虚）。
    const auto blend = [](unsigned char fg, unsigned char bg) {
        return static_cast<unsigned char>(std::lround(bg + (fg - bg) * 0.40));
    };
    return wxColour(blend(tk.text_primary.r, tk.window_bg.r),
                    blend(tk.text_primary.g, tk.window_bg.g),
                    blend(tk.text_primary.b, tk.window_bg.b));
}

int TocListView::TextOriginX() const
{
    // 统一左起点（含 2px 竖条槽位）：>= 12 DIP，所有层级都从这里起算缩进。
    return std::max(static_cast<int>(std::lround(12.0 * DpiS())), PadX());
}

int TocListView::ListBottom() const { return GetClientSize().GetHeight(); }

int TocListView::RowRoomPx(wxDC& dc, int row) const
{
    // 决策表 B 组缺陷项：这里过去少减折叠列（TriZoneW），比绘制宽 20 DIP，
    // 于是 needs_scroll/截断按「装得下」判、实际画不到。现在与 OnPaint 同源：
    //   titleRight = sz.x − RightPad() − TriZoneW()
    //   room       = titleRight − TitleColX() − (父行 ? triW : 0)
    // ⇒ 叶子 176 / 父行 166（面板 220）。父行只让出三角本体（不再多让 4）。
    const wxSize sz = GetClientSize();
    const int panelW = sz.x > 0 ? sz.x : PanelW();
    // 行布局缓存（性能前置）：键 = (面板宽, 主题快照, 行集合版本)。主题用快照地址而不是
    // theme::id()——自定义主题的 id 恒为 −1，会缓存住上一套色。
    const void* snap = &theme::current();
    if (panelW != m_roomCacheW || snap != m_roomCacheTheme || m_roomCacheRows != RowCount()) {
        m_roomCache.assign(m_rows.size(), -1);
        m_roomCacheW = panelW;
        m_roomCacheTheme = snap;
        m_roomCacheRows = RowCount();
    }
    if (row >= 0 && row < static_cast<int>(m_roomCache.size()) && m_roomCache[static_cast<size_t>(row)] >= 0)
        return m_roomCache[static_cast<size_t>(row)];
    const int titleRight = std::max(PadX() + Em() * 3, panelW - RightPad() - TriZoneW());
    if (row < 0 || row >= static_cast<int>(m_rows.size()))
        return std::max(0, titleRight - TitleColX());
    const toc_model::Row& r = m_rows[static_cast<size_t>(row)];
    const toc_model::Node& n = m_model.nodes[static_cast<size_t>(r.node)];
    const int triW = n.children.empty() ? 0 : std::max(8, static_cast<int>(std::lround(10 * DpiS())));
    (void)dc;
    const int room = std::max(0, titleRight - TitleColX() - triW);
    m_roomCache[static_cast<size_t>(row)] = room;
    return room;
}

int TocListView::TitlePx(wxDC& dc, int row) const
{
    if (row < 0 || row >= static_cast<int>(m_rows.size())) return 0;
    const toc_model::Row& r = m_rows[static_cast<size_t>(row)];
    const toc_model::Node& n = m_model.nodes[static_cast<size_t>(r.node)];
    // 必须与 OnPaint 的行字体同源（RowFont(depth)）：之前这里按别的字号量，
    // 量出的宽度比实际大 ~15%，于是 span 偏大 → 滚到尾部整行空白。
    dc.SetFont(RowFont(r.depth));
    return dc.GetTextExtent(wxString::FromUTF8(n.label.c_str())).x;
}

int TocListView::PinnedRowForProbe() const
{
    if (m_rows.empty()) return -1;
    const int topRow = std::clamp(m_top, 0, static_cast<int>(m_rows.size()) - 1);
    for (int row = topRow; row >= 0; --row) {
        if (m_rows[static_cast<size_t>(row)].depth == 0)
            return RowTopOf(row) < ListTop() ? row : -1;
    }
    return -1;
}

std::string TocListView::ProbeRowGrid()
{
    wxScreenDC dc;
    std::string out;
    out += "pad_x=" + std::to_string(PadX()) + " title_x=" + std::to_string(TitleColX()) +
           " list_top=" + std::to_string(ListTop()) + " numbering=none\n";
    const int end = std::min(VisibleEnd(), static_cast<int>(m_rows.size()));
    for (int row = m_top; row < end; ++row) {
        const toc_model::Row& r = m_rows[static_cast<size_t>(row)];
        const toc_model::Node& n = m_model.nodes[static_cast<size_t>(r.node)];
        const wxFont f = RowFont(r.depth);
        dc.SetFont(f);
        out += "row=" + std::to_string(row) + " depth=" + std::to_string(r.depth) +
               " font_px=" + std::to_string(f.GetPixelSize().y) +
               " weight=" + std::to_string(f.GetWeight()) +
               " h=" + std::to_string(RowHeightAt(row)) +
               " gap=" + std::to_string(RowTopGapAt(row)) +
               " top=" + std::to_string(RowTopOf(row)) +
               " title_x=" + std::to_string(TitleColX()) +
               " room_px=" + std::to_string(RowRoomPx(dc, row)) +
               " label=" + n.label + "\n";
    }
    return out;
}

int TocListView::CollapsibleRowsForProbe() const
{
    int n = 0;
    for (const toc_model::Row& r : m_rows) n += m_model.nodes[static_cast<size_t>(r.node)].children.empty() ? 0 : 1;
    return n;
}

int TocListView::CollapsedRowsForProbe() const
{
    int n = 0;
    for (const toc_model::Row& r : m_rows) {
        const toc_model::Node& node = m_model.nodes[static_cast<size_t>(r.node)];
        n += (!node.children.empty() && !node.expanded) ? 1 : 0;
    }
    return n;
}

std::string TocListView::ProbeTruncation()
{
    wxScreenDC dc;
    const int panelW = GetClientSize().x;
    const int titleMaxX = std::max(PadX() + Em() * 3, panelW - RightPad());
    const int triW0 = std::max(8, static_cast<int>(std::lround(10 * DpiS())));
    int rows = 0, flat = 0, indented = 0, flatMax = 0, indentMax = 0;
    for (const toc_model::Row& r : m_rows) {
        const toc_model::Node& n = m_model.nodes[static_cast<size_t>(r.node)];
        dc.SetFont(RowFont(r.depth));
        const int w = dc.GetTextExtent(wxString::FromUTF8(n.label.c_str())).x;
        const int tri = n.children.empty() ? 0 : triW0 + 4;
        // 无缩进（spec §12）：四级同一标题列。
        const int roomFlat = std::max(0, titleMaxX - TitleColX() - tri);
        // 有缩进（旧口径对照臂）：12 DIP/级、封顶 3 级。只为回答「缩进会不会更糟」，
        // 不参与布局（C19 后产品是零缩进）。
        const int indent = static_cast<int>(std::lround(
            12.0 * std::clamp(r.depth, 0, 3) * DpiS()));
        const int roomIndent = std::max(0, titleMaxX - TitleColX() - indent - tri);
        if (w > roomFlat) ++flat;
        if (w > roomIndent) ++indented;
        flatMax = std::max(flatMax, w - roomFlat);
        indentMax = std::max(indentMax, w - roomIndent);
        ++rows;
    }
    if (rows == 0) return "trunc_rows=0\n";
    const double pctFlat = 100.0 * flat / rows;
    const double pctIndent = 100.0 * indented / rows;
    char buf[640];
    std::snprintf(buf, sizeof(buf),
                  "trunc_rows=%d panel_w=%d title_col_x=%d title_max_x=%d "
                  "flat_trunc=%d flat_pct=%.1f indent_trunc=%d indent_pct=%.1f "
                  "delta_pp=%.1f flat_over_max=%d indent_over_max=%d collapsible=%d collapsed=%d"
                  " sel_writes=%d tip_active=%d\n",
                  rows, panelW, TitleColX(), titleMaxX, flat, pctFlat, indented, pctIndent,
                  pctFlat - pctIndent, flatMax, indentMax, CollapsibleRowsForProbe(),
                  CollapsedRowsForProbe(),
                  m_selWrites, m_tipOverlayActive ? 1 : 0);
    return std::string(buf);
}

std::string TocListView::ProbeRowWidths()
{
    wxScreenDC dc;
    std::string out;
    const int end = VisibleEnd();
    int shown = 0;
    for (int row = m_top; row < end && shown < 12; ++row, ++shown) {
        const toc_model::Row& r = m_rows[static_cast<size_t>(row)];
        const toc_model::Node& n = m_model.nodes[static_cast<size_t>(r.node)];
        const int room = RowRoomPx(dc, row);
        const int title = TitlePx(dc, row);
        out += "row=" + std::to_string(row) + " depth=" + std::to_string(r.depth) +
               " room=" + std::to_string(room) + " title=" + std::to_string(title) +
               " top=" + std::to_string(RowTopOf(row)) +
               " h=" + std::to_string(RowHeightAt(row)) +
               " need_scroll=" + (title > room ? "1" : "0") + " has_kids=" +
               (n.children.empty() ? "0" : "1") + " label=" + n.label + "\n";
    }
    if (shown == 0) out = "rows=0\n";
    return out;
}

std::string TocListView::ProbeHoverLoop()
{
    // 复现覆盖窗的 show/hide 闭环：显示 → 光标落在窗内 → 离开事件 → 光标原地不再动一次 motion。
    std::string out = "mode=single_line";
    const int row = FirstTruncatedRow();
    if (row < 0) return out + " row=-1(no_truncated_row)";
    SetExpandedRow(row);
    const wxPoint cur(PadX() + 40, RowTopOf(row) + RowHeightAt(row) / 2);
    const wxPoint cursor = ClientToScreen(cur);
    const wxRect tip = m_tip.ScreenRect();
    const bool inside = tip.width > 0 && tip.height > 0 && tip.Contains(cursor);
    const int showsBefore = m_tipShows;
    const int hidesBefore = m_tipHides;
    {
        wxMouseEvent leav(wxEVT_LEAVE_WINDOW);
        leav.SetPosition(wxPoint(0, 0));
        GetEventHandler()->ProcessEvent(leav);
    }
    const bool shownAfterLeave = m_tip.Visible();
    {
        wxMouseEvent mot(wxEVT_MOTION);
        mot.SetPosition(cur);
        GetEventHandler()->ProcessEvent(mot);
    }
    const int hoverAfter = m_hover;
    {
        wxTimerEvent te(m_hoverTimer.GetId());
        OnHoverTimer(te);
    }
    const bool shownAgain = m_tip.Visible();
    out += std::string(" row=") + std::to_string(row) + " tip_w=" + std::to_string(tip.width) +
           " tip_h=" + std::to_string(tip.height) +
           " cursor_in_tip=" + (inside ? "1" : "0") +
           " tip_visible_after_leave=" + (shownAfterLeave ? "1" : "0") +
           " hover_after_motion=" + std::to_string(hoverAfter) +
           " tip_visible_again=" + (shownAgain ? "1" : "0") +
           " shows=" + std::to_string(m_tipShows - showsBefore) +
           " hides=" + std::to_string(m_tipHides - hidesBefore);
    return out;
}

wxColour TocListView::RowInk(const theme::ThemeTokens& tk, int depth, bool selected) const
{
    // 决策表：当前行填充 bg_row_active 后，字色仍须 CR ≥ 4.5（对**块底**算，不是对 window_bg）。
    // 五主题 T3 实测 4.63/4.73/6.00/4.84/6.71 本来就过 ⇒ 只有个别主题不达标才降到 T2。
    wxColour c = DepthInk(tk, depth);
    if (!selected) return c;
    const ColorRGBA8 rgba{ 255, c.Red(), c.Green(), c.Blue() };
    if (theme::contrast_ratio(rgba, tk.bg_row_active) >= 4.5f) return c;
    return DepthInk(tk, 1);
}

wxColour TocListView::DepthInk(const theme::ThemeTokens& tk, int depth) const
{
    // 决策表 C 组：三级灰度走**目录专用 token**（ink_1/ink_2/ink_3，由 derive_toc_tiers
    // 单源算出：五套预设锁定 hex、自定义主题按 bg_row_active 二分夹紧）。
    // 旧的「按比例 lerp + 4.52 二分夹紧」整段删除——夹紧已由 token 表承担，
    // 两套并存会让新 token 被旧夹紧覆盖。
    switch (TierOf(depth)) {
    case 0: return wxColour(tk.ink_1.r, tk.ink_1.g, tk.ink_1.b);
    case 1: return wxColour(tk.ink_2.r, tk.ink_2.g, tk.ink_2.b);
    default: return wxColour(tk.ink_3.r, tk.ink_3.g, tk.ink_3.b);
    }
}

TocListView::RowKind TocListView::RowKindOf(int row) const
{
    if (row < 0 || row >= static_cast<int>(m_rows.size())) return RowKind::Chapter;
    const toc_model::Row& r = m_rows[static_cast<size_t>(row)];
    if (r.node < 0 || r.node >= static_cast<int>(m_model.nodes.size())) return RowKind::Chapter;
    const toc_model::Node& n = m_model.nodes[static_cast<size_t>(r.node)];
    if (!n.children.empty()) {
        // 顶级分组 = 卷；更深的分组按「是不是最深那层」分篇/章（v8 表格口径）。
        if (n.depth == 0) return RowKind::Volume;
        return n.depth == m_lastGroupDepth ? RowKind::Chapter : RowKind::Part;
    }
    if (n.parent < 0) return RowKind::Chapter;
    const toc_model::Node& parent = m_model.nodes[static_cast<size_t>(n.parent)];
    return (!parent.children.empty() && parent.depth == 0) ? RowKind::Chapter : RowKind::Section;
}

int TocListView::LineHeightDip(int depth) const
{
    // spec §12/§23 定稿：节距 36/30/26/22/22 = 行高 22/20/18/18/18 + 上距 14/10/8/4/4
    // （两行折行时 0 间距，行高 ×2）。
    // L1 22 → 24（Captain 11:50：blockH=rowH 时 22 只给文字留 2–3 px；节距 36 → 38，
    // 其余级不动，一屏仍 19–20 条）。
    static constexpr int kLineDip[3] = { 24, 20, 20 };
    return kLineDip[TierOf(depth)];
}

int TocListView::RowHeightAt(int row) const
{
    if (row >= 0 && row < static_cast<int>(m_rows.size())) {
        const toc_model::Row& r0 = m_rows[static_cast<size_t>(row)];
        const toc_model::Node& n0 = m_model.nodes[static_cast<size_t>(r0.node)];
        // 单行化：行高只由 tier 的文本行高决定，不再量宽折行（WrapLinesFor 已删）。
        const int lineH = static_cast<int>(std::lround(LineHeightDip(r0.depth) * DpiS()));
        return std::max(12, lineH);
    }
    return RowHeight(RowKindOf(row));
}

void TocListView::RebuildHeights()
{
    m_dbgRebuildW = GetClientSize().x;
    if (wrap_dbg_on()) {
        std::fprintf(stderr, "wrap-rebuild: client_w=%.1f rows=%d%c",
                     static_cast<double>(m_dbgRebuildW), static_cast<int>(m_rows.size()), 10);
        std::fflush(stderr);
    }
    m_rowTop.assign(m_rows.size() + 1, 0);
    const int n = static_cast<int>(m_rows.size());
    for (int i = 0; i < n; ++i) {
        // 上距属于「这一行的上方」，所以它算在下一行的行顶里，而不是本行。
        // 旧写法把 gap(i) 加在 h(i) 前 ⇒ 12 落在 L1 行下方、组间实际只有 4（实测）。
        const int nextGap = (i + 1 < n) ? RowTopGapAt(i + 1) : 0;
        m_rowTop[static_cast<std::size_t>(i) + 1] =
            m_rowTop[static_cast<std::size_t>(i)] + RowHeightAt(i) + nextGap;
    }
    m_totalH = m_rowTop.empty() ? 0 : m_rowTop.back();
}

int TocListView::RowTopOf(int row) const
{
    if (m_rowTop.empty()) return ListTop();
    const std::size_t base =
        static_cast<std::size_t>(std::clamp(m_top, 0, static_cast<int>(m_rows.size())));
    const std::size_t r = static_cast<std::size_t>(std::clamp(row, 0, static_cast<int>(m_rows.size())));
    return ListTop() + m_rowTop[r] - m_rowTop[base];
}

int TocListView::VisibleEnd() const
{
    const int bottom = GetClientSize().GetHeight();
    int row = std::clamp(m_top, 0, static_cast<int>(m_rows.size()));
    while (row < static_cast<int>(m_rows.size()) && RowTopOf(row) < bottom) ++row;
    return row;
}

// 钩子取证（判据①）：把列表滚到真正末尾，回答三个数——首屏行数 / 全部可见行数 /
// 末尾行是否可见且能被命中。只在「滚到底」这一态下断言，才证明用户到了最后一条，
// 而不是列表被截断后恰好填满一屏。
std::string TocListView::VerifyScrollToEnd()
{
    const int vis = VisRows();
    m_top = MaxTop();
    const int n = static_cast<int>(m_rows.size());
    const int end = VisibleEnd();
    const int lastRow = n - 1;
    int lastHit = -2;
    int lastH = 0;
    std::string lastLabel;
    if (lastRow >= 0) {
        lastH = RowHeightAt(lastRow);
        lastHit = RowAt(wxPoint(GetClientSize().x / 2, RowTopOf(lastRow) + lastH / 2));
        const toc_model::Row& r = m_rows[static_cast<std::size_t>(lastRow)];
        if (r.node >= 0 && r.node < static_cast<int>(m_model.nodes.size()))
            lastLabel = m_model.nodes[static_cast<std::size_t>(r.node)].label;
    }
    Refresh(false);
    std::string out = "first_screen_rows=" + std::to_string(vis) + " rows=" + std::to_string(n) +
                      " top=" + std::to_string(m_top) + " end=" + std::to_string(end) +
                      " last_row=" + std::to_string(lastRow) + " last_hit=" + std::to_string(lastHit) +
                      " last_visible=" + ((lastRow >= 0 && lastRow >= m_top && lastRow < end) ? "1" : "0") +
                      " last_row_h=" + std::to_string(lastH) + " last_label=" + lastLabel;
    return out;
}

int TocListView::MaxTop() const
{
    // 最后一个「还能填满行区」的起始行：从末尾往前累加，累计高度超过行区即停。
    const int listH = std::max(1, GetClientSize().GetHeight() - ListTop());
    const int n = static_cast<int>(m_rows.size());
    int acc = 0;
    int i = n;
    while (i > 0 && acc + RowHeightAt(i - 1) <= listH) {
        acc += RowHeightAt(i - 1);
        --i;
    }
    return std::clamp(i, 0, n);
}


std::string TocListView::VerifyRowHitTest(bool collapseToVolume)
{
    if (collapseToVolume) {
        for (int i = 0; i < static_cast<int>(m_model.nodes.size()); ++i) {
            toc_model::Node& node = m_model.nodes[static_cast<size_t>(i)];
            if (node.children.empty()) continue;
            bool onCurrentPath = false;
            if (m_sel >= 0) {
                for (int p = m_model.nodes[static_cast<size_t>(m_sel)].parent; p >= 0;
                     p = m_model.nodes[static_cast<size_t>(p)].parent) {
                    if (p == i) { onCurrentPath = true; break; }
                }
            }
            node.expanded = (node.depth == 0) || onCurrentPath;
        }
        m_hover = -1;
        m_expandRow = -1;
        Relayout();
        if (m_sel >= 0) EnsureVisible(m_sel);
    }
    std::string out = "rows=" + std::to_string(m_rows.size()) + " top=" + std::to_string(m_top) +
                      " total_h=" + std::to_string(m_totalH) + " view_h=" +
                      std::to_string(GetClientSize().GetHeight());
    const int end = VisibleEnd();
    int pass = 0;
    int fail = 0;
    for (int row = m_top; row < end; ++row) {
        const int h = RowHeightAt(row);
        const int hitMid = RowAt(wxPoint(GetClientSize().x / 2, RowTopOf(row) + h / 2));
        const bool hitTop = RowAt(wxPoint(GetClientSize().x / 2, RowTopOf(row))) == row;
        const bool hitBottom = RowAt(wxPoint(GetClientSize().x / 2, RowTopOf(row) + h - 1)) == row;
        if (hitMid == row && hitTop && hitBottom) {
            ++pass;
        } else {
            ++fail;
            out += " FAIL(row=" + std::to_string(row) + " mid=" + std::to_string(hitMid) +
                   " top_ok=" + (hitTop ? "1" : "0") + " bottom_ok=" + (hitBottom ? "1" : "0") + ")";
        }
    }
    const int selRow = m_sel >= 0 ? toc_model::row_of_node(m_rows, m_sel) : -1;
    const bool selVisible = selRow >= m_top && selRow < end;
    out += " hit_pass=" + std::to_string(pass) + " hit_fail=" + std::to_string(fail) +
           " sel_row=" + std::to_string(selRow) + " sel_visible=" + (selVisible ? "1" : "0");
    // 空断言闸：一行都没验到时不许 PASS。实测踩过——钩子在开书前就被消费，
    // rows=0 也会输出 `hit_pass=0 hit_fail=0 PASS`，看起来绿实际上是「什么都没测」。
    if (pass == 0) out += " FAIL(empty:no_rows_checked)";
    else out += (fail == 0 && (m_sel < 0 || selVisible)) ? " PASS" : " FAIL";
    return out;
}

int TocListView::ContentW() const
{
    const int w = GetClientSize().GetWidth();
    return std::max(0, w - PadX() * 2 - (BarShown() ? BarW() + 4 : 0));
}

int TocListView::RowAt(const wxPoint& p) const
{
    if (p.y < ListTop() || m_rowTop.empty()) return -1;   // 过滤框区域不是行
    // 行高不等 → 按累积高度反查（二分），不再用「除以行高」。
    const int base = std::clamp(m_top, 0, static_cast<int>(m_rows.size()));
    const int want = m_rowTop[static_cast<std::size_t>(base)] + (p.y - ListTop());
    auto it = std::upper_bound(m_rowTop.begin(), m_rowTop.end(), want);
    int row = static_cast<int>(it - m_rowTop.begin()) - 1;
    if (row < base) row = base;
    return row >= 0 && row < static_cast<int>(m_rows.size()) ? row : -1;
}

int TocListView::NodeAt(const wxPoint& p) const
{
    const int row = RowAt(p);
    return row < 0 ? -1 : m_rows[static_cast<size_t>(row)].node;
}

int TocListView::NodeAtRow(int row) const
{
    return row >= 0 && row < static_cast<int>(m_rows.size())
               ? m_rows[static_cast<size_t>(row)].node
               : -1;
}

wxRect TocListView::BarRect() const
{
    const wxSize sz = GetClientSize();
    const int w = BarW();
    const int top = ListTop();
    return wxRect(sz.x - w - 2, top + 2, w, std::max(1, sz.y - top - 4));
}

wxRect TocListView::BarHitRect() const
{
    const wxRect bar = BarRect();
    const wxSize sz = GetClientSize();
    const int hitW = 24;
    const int x = std::max(0, bar.x + bar.width - hitW);
    int h = std::max(24, bar.height);
    int y = bar.y;
    if (y + h > sz.y) y = std::max(0, sz.y - h);
    return wxRect(x, y, hitW, h);
}

wxRect TocListView::ThumbRect() const
{
    const wxRect bar = BarRect();
    if (m_rows.empty() || m_totalH <= 0) return bar;
    const int listH = std::max(1, GetClientSize().GetHeight() - ListTop());
    const int thumbH = std::max(24, bar.height * std::min(listH, m_totalH) / m_totalH);
    const int maxTopPx = std::max(1, m_totalH - listH);
    const std::size_t baseTop =
        m_rowTop[static_cast<std::size_t>(std::clamp(m_top, 0, static_cast<int>(m_rows.size())))];
    const int y = bar.y + (bar.height - thumbH) * std::min(maxTopPx, static_cast<int>(baseTop)) / maxTopPx;
    return wxRect(bar.x, y, bar.width, std::min(thumbH, bar.height));
}

void TocListView::ScrollTo(int top)
{
    m_top = std::clamp(top, 0, MaxTop());
    // 滚动后光标下的行已换成别的条目：收起浮层，避免「浮层属于谁」变得含糊。
    m_hoverTimer.Stop();
    m_expandRow = -1;
    HideTipOverlay();
    Refresh(false);
}

void TocListView::SetSelectedNode(int node, bool ensureVisible)
{
    const int sel = (node >= 0 && node < static_cast<int>(m_model.nodes.size())) ? node : -1;
    // 过滤中当前章节换了（滚动到别的章）：把新当前章的链并进保留集，
    // 否则「当前章节仍要在列表里可见/可标记」只对过滤那一刻的章节成立。
    if (!m_filter.empty() && sel >= 0 && sel != m_sel &&
        sel < static_cast<int>(m_plan.keep.size()) && !m_plan.keep[static_cast<size_t>(sel)]) {
        m_sel = sel;
        ApplyFilterRows();
        m_top = std::clamp(m_top, 0, MaxTop());
        Refresh(false);
        if (ensureVisible) EnsureVisible(sel);
        return;
    }
    const bool changed = sel != m_sel;
    const int topBefore = m_top;
    // 三态拆分：同值不重写（判据：光标不动连翻 60 帧，写入次数 = 0）。
    if (changed) ++m_selWrites;
    m_sel = sel;
    if (changed) StartSelAnim(sel);
    // sync_nav 每滚动帧都会回写选中：只有选中或可视位置真的变化才重绘，
    // 否则目录栏每帧整栏重画（滚动卡顿来源之一）。
    if (ensureVisible && m_sel >= 0) EnsureVisible(m_sel);   // 内部按需 Refresh
    if (changed && m_top == topBefore) Refresh(false);
}

void TocListView::ClearSelection()
{
    m_sel = -1;
    Refresh(false);
}

void TocListView::EnsureVisible(int node)
{
    if (node < 0) return;
    const int topBefore = m_top;
    bool revealed = false;
    if (toc_model::row_of_node(m_rows, node) < 0) {
        // 目标被折叠隐藏：展开祖先链（自身保持折叠，与旧懒加载口径一致）。
        toc_model::reveal(m_model, node, false);
        m_lastGroupDepth = 0;
    for (const auto& node : m_model.nodes)
        if (!node.children.empty() && node.depth > m_lastGroupDepth) m_lastGroupDepth = node.depth;
    toc_model::visible_rows(m_model, m_rows);
    RebuildHeights();
        revealed = true;
    }
    const int row = toc_model::row_of_node(m_rows, node);
    if (row < 0) return;
    if (row < m_top) m_top = row;
    else if (row >= m_top + VisRows()) m_top = row - VisRows() + 1;
    m_top = std::clamp(m_top, 0, MaxTop());
    // SIMP-97（WCAG 2.4.11）：吸顶组头会盖住顶部那一行——焦点行不能落在吸顶头下面。
    for (int guard = 0; guard < 8 && m_top > 0; ++guard) {
        const int topRow = std::clamp(m_top, 0, static_cast<int>(m_rows.size()) - 1);
        int pin = -1;
        for (int r = topRow; r >= 0; --r) {
            const toc_model::Row& cr = m_rows[static_cast<size_t>(r)];
            const toc_model::Node& cn = m_model.nodes[static_cast<size_t>(cr.node)];
            if (cr.depth == 0 && !cn.children.empty()) { pin = r; break; }
        }
        if (pin < 0 || RowTopOf(pin) >= ListTop()) break;
        if (RowTopOf(row) >= ListTop() + RowHeightAt(pin)) break;
        --m_top;
    }
    // 仅展开/可视位置真的变化才重绘，避免 sync_nav 每滚动帧整栏重画。
    if (revealed || m_top != topBefore) Refresh(false);
}

void TocListView::ExpandAll()
{
    toc_model::expand_all(m_model);
    Relayout();
}

void TocListView::CollapseAll()
{
    toc_model::collapse_all(m_model);
    Relayout();
}

void TocListView::ToggleNode(int node)
{
    if (!toc_model::has_children(m_model, node)) return;
    const bool on = !m_model.nodes[static_cast<size_t>(node)].expanded;
    toc_model::set_expanded(m_model, node, on);
    Relayout();
    if (m_sel >= 0) EnsureVisible(m_sel);
}

void TocListView::MoveSelection(int delta, bool activate)
{
    if (m_rows.empty()) return;
    int row = m_sel >= 0 ? toc_model::row_of_node(m_rows, m_sel) : -1;
    row = std::clamp(row + delta, 0, static_cast<int>(m_rows.size()) - 1);
    const int node = m_rows[static_cast<size_t>(row)].node;
    SetSelectedNode(node, true);
    // 键盘用户同样能看到被截断的全名：选中即展开，不等定时器。
    m_hoverTimer.Stop();
    const bool truncated = row < static_cast<int>(m_truncated.size()) &&
                           m_truncated[static_cast<size_t>(row)];
    SetExpandedRow(truncated ? row : -1);
    Refresh(false);
    if (activate && OnActivate) OnActivate(node);
}

void TocListView::OnSize(wxSizeEvent& e)
{
    m_top = std::clamp(m_top, 0, MaxTop());
    m_axisStale = true;   // 可用宽变了，每级轴宽与降级判定要重算
    RebuildHeights();     // 折行判定依赖面板宽：宽度变了必须重算行高（否则沿用旧宽度的折行结果）
    UpdateSinkCaret();    // 1px 承接器跟着过滤框走
    Refresh(false);
    e.Skip();
}

void TocListView::OnPaint(wxPaintEvent&)
{
    wxAutoBufferedPaintDC dc(this);
    const wxSize sz = GetClientSize();
    const theme::ThemeTokens& tk = theme::current();

    dc.SetBackground(wxBrush(col(tk.window_bg)));
    dc.Clear();
    {
        const int nRows = RowCount();
        m_paintX.assign(static_cast<size_t>(std::max(0, nRows)), -1);
        m_paintDepth.assign(static_cast<size_t>(std::max(0, nRows)), -1);
        m_paintLabel.assign(static_cast<size_t>(std::max(0, nRows)), std::string());
    }

    const int padX = PadX();
    const int listTop = ListTop();
    // 右列（页码/百分比）已按用户定稿去掉：标题吃满可用宽，右内边距只留滚动条空位。
    // 右侧折叠列（20 DIP）让出来：标题永远不会压到指示器上。
    const int titleRight = std::max(padX, sz.x - RightPad() - TriZoneW());

    if (m_axisStale) RebuildAxis(dc);
    if (m_truncated.size() != m_rows.size()) m_truncated.assign(m_rows.size(), false);

    const bool v9 = toc_v9_enabled();
    // spec §12：字号/字重按层级取（RowFont(depth)），不再「全表一个字号 + 缩进」。
    const wxFont chapterFont = RowFont(2);
    const int titleMaxX = std::max(padX + Em() * 3, titleRight);

    // 行区裁剪在过滤框下方：行、选中底色、全名浮层都不会压到过滤框上。
    dc.SetClippingRegion(0, listTop, sz.x, std::max(0, sz.y - listTop));
    for (int row = m_top; row < static_cast<int>(m_rows.size()); ++row) {
        if (RowTopOf(row) >= sz.y) break;
        const toc_model::Row& r = m_rows[static_cast<size_t>(row)];
        if (r.node < 0 || r.node >= static_cast<int>(m_model.nodes.size())) continue;
        const toc_model::Node& n = m_model.nodes[static_cast<size_t>(r.node)];
        const int y = RowTopOf(row);
        const bool selected = r.node == m_sel;
        // 卷行 = 顶级分组行（spec §5：L1 14/700 ink，前 +16 上距 + 1 条细线）。
        const bool group = (r.depth == 0 && !n.children.empty());
        // 扁平书（无卷层）里 depth 0 就是「章」：按 L2 一档呈现，不套卷的大字重。
        const int lvl = (r.depth == 0 && n.children.empty()) ? 1 : r.depth;

        const int rowH = RowHeightAt(row);

        // 底块（spec §23 定稿）：高 = 行高（上下 0 外扩，L5 只剩 4 DIP 外扩即黏连）、
        // 左缘 6 / 右缘 sz.x − 6、圆角 3；**悬停块与选中块同边界**（悬停曾整行铺满，
        // 宽度会跳变）；两行折行时行高已是两行之和，块自然包住两行。
        // 决策表 `toc_block_geom` + 悬停裁定（2026-12-23 22:xx）：
        //   当前行 = 填充 bg_row_active；悬停行 = 1 DIP 描边、无填充、同几何不外扩；
        //   悬停落在当前行时不画描边（一块区域 ≤1 种边界手段）。
        //   块 x = 6..210（滚动条 212..217），高 = 行高，圆角 3。
        const int bx = static_cast<int>(std::lround(6 * DpiS()));
        const int bRight = std::max(bx, sz.x - static_cast<int>(std::lround(10 * DpiS())));
        const int bw = std::max(0, bRight - bx);
        const int brad = static_cast<int>(std::lround(3 * DpiS()));
        if (selected) {
            // 动效（决策表 `motion_curve`）：当前行填充 90 ms 进、0 ms 出；系统「减少动画」
            // 或 SR_REDUCE_MOTION=1 时归 0。悬停描边一律 0 ms（1 DIP 线没有可淡入的面）。
            dc.SetPen(*wxTRANSPARENT_PEN);
            wxColour fill = col(tk.bg_row_active);
            if (m_animNode == r.node && m_animStartMs > 0) {
                const double t = std::min(1.0, static_cast<double>(TipNowMs() - m_animStartMs) / 90.0);
                auto ch = [t](int a, int b) {
                    return static_cast<unsigned char>(a + (b - a) * t + 0.5);
                };
                fill = wxColour(ch(tk.window_bg.r, tk.bg_row_active.r),
                                ch(tk.window_bg.g, tk.bg_row_active.g),
                                ch(tk.window_bg.b, tk.bg_row_active.b));
            }
            dc.SetBrush(wxBrush(fill));
            dc.DrawRoundedRectangle(bx, y, bw, rowH, brad);
        } else if (row == m_hover) {
            // 1 DIP 硬切描边：与表头发丝线共用实色（toc_hairline），装饰性补充，
            // 不按 WCAG 1.4.11 的 3:1（键盘可达路径由 focus ring 承担）。
            // 用 round-rect 描边而非 4 条 DrawRectangle：后者在 x.5 相位会整条消失。
            dc.SetBrush(*wxTRANSPARENT_BRUSH);
            dc.SetPen(wxPen(col(tk.rule_hairline), std::max(1, static_cast<int>(std::lround(1 * DpiS())))));
            dc.DrawRoundedRectangle(bx, y, bw, std::max(1, rowH - 1), brad);
        }

        // 焦点环（决策表：2 DIP 厚 + 外扩 1 DIP，面积 912/896 px² 达 SC 2.4.13；
        // 0 ms 硬切，环先画字后画——T3 行净空只有 0.25 DIP，反序会在字顶粘灰边）。
        if (r.node == m_sel && HasFocus()) {
            uikit::FocusRing ring;
            ring.color = col(tk.focus_ring);
            ring.width = std::max(1, static_cast<int>(std::lround(2 * DpiS())));
            ring.insetLeft = ring.insetTop = ring.insetRight = 1;
            ring.insetBottom = 0;
            ring.radius = brad + 1;
            uikit::DrawFocusRing(dc, wxRect(bx, y, bw, rowH), ring);
        }

        // 结构发丝线（决策表 `toc_hairline`）：只出现在**跨组回退**处，1 整像素矩形
        // （不用 DrawLine：1 DIP 线在 100% 会整条消失/半灰），满宽无圆角，
        // 且只画在 window_bg 上（本行既非选中也非悬停）。
        if (row > m_top && r.depth < m_rows[static_cast<size_t>(row - 1)].depth && !selected &&
            row != m_hover) {
            dc.SetPen(*wxTRANSPARENT_PEN);
            dc.SetBrush(wxBrush(col(tk.rule_hairline)));
            dc.DrawRectangle(0, y, sz.x, 1);
        }

        // spec §12：**所有 L1 组之间的分隔线全部删除**——行与行靠留白、字号与
        // 灰度阶梯区分；全表只有表头下方那 1 根（见 DrawHeaderIdle）。

        // 当前项不再画左侧竖条（SIMP-45：整行底块已足够，一块区域只留一种边界手段）。

        dc.SetFont(RowFont(r.depth));
        const int textH = dc.GetCharHeight();
        // v9：文字落在行内（组间留白之后），垂直居中；行高统一 → 基线间隔恒定。
        const int textY = y + (rowH - textH) / 2;

        // C19：不画前置编号（也不再为它留列），标题起在左内边距；层级由字号/字重/
        // 灰度/上距表达（C3：不缩进）。
        int x = TitleColX();

        // 标题：截断在页码前。字号/字重与 TitlePx() 同源（RowFont(depth)），
        // 否则「量出来的宽」和「画出来的宽」会分叉（历史上就是这么滚出空行的）。
        const wxFont rowFont = RowFont(r.depth);
        dc.SetFont(rowFont);
        const wxString label = wxString::FromUTF8(n.label.c_str());
        wxString shown = label;
        // 指示器不再跟在文字后面：它占的是右侧折叠列，标题只需让出那一列。
        const bool hasKids = !n.children.empty();
        // 决策表 B 组：绘制可画宽与 RowRoomPx() 同源（叶 176 / 父 166），
        // 判据「同一行 RowRoomPx == OnPaint room」差 0。
        const int room = RowRoomPx(dc, row);


        // 单行化（用户「长标题不能两行」）：截断走 U+2026，与判据同一处来源。
        shown = uikit::Ellipsize(dc, label, room);
        const bool truncated = shown != label;
        m_truncated[static_cast<size_t>(row)] = truncated;

        const auto& ink = v9 ? (selected ? tk.text_primary : tk.text_primary)
                              : (group   ? tk.text_muted
                                 : n.note ? tk.text_secondary
                                 : (r.depth >= 2 ? tk.text_secondary : tk.text_primary));
        int labelEndX = x;
        // v7：过滤生效时命中片段用「accent_soft 底 + accent 粗体」（与查找结果
        // 列表同一套命中样式）。命中落在被截断掉的尾部时不高亮——高亮不能越过省略号。
        const size_t hit = m_filter.empty() ? std::string::npos
                                            : toc_model::find_match(n.label, m_filter);
        const size_t keptChars = truncated ? shown.length() - 1 : shown.length();
        const size_t headBytes = hit == std::string::npos
                                     ? 0
                                     : std::string(label.Left(keptChars).utf8_str()).size();
        if (hit != std::string::npos && hit + m_filter.size() <= headBytes) {
            const std::string before = n.label.substr(0, hit);
            const std::string matched = n.label.substr(hit, m_filter.size());
            const std::string after = n.label.substr(hit + m_filter.size(),
                                                     headBytes - hit - m_filter.size());
            wxFont hitFont = rowFont;
            hitFont.MakeBold();
            const wxString wBefore = wxString::FromUTF8(before.c_str());
            const wxString wMatched = wxString::FromUTF8(matched.c_str());
            const wxString wAfter = wxString::FromUTF8(after.c_str());
            dc.SetTextForeground(v9 ? RowInk(tk, r.depth, selected) : col(ink));
            dc.DrawText(wBefore, labelEndX, textY);
            labelEndX += dc.GetTextExtent(wBefore).x;
            dc.SetFont(hitFont);
            const wxSize hm = dc.GetTextExtent(wMatched);
            const int hp = std::max(1, Em() / 7);
            dc.SetPen(*wxTRANSPARENT_PEN);
            dc.SetBrush(wxBrush(col(tk.accent_soft)));
            dc.DrawRectangle(labelEndX - hp, textY - hp, hm.x + hp * 2,
                             std::max(hm.y, dc.GetCharHeight()) + hp * 2);
            // 命中字色用 accent_hit（反解值），不用 accent 直画：accent 在 Sepia 只有 4.03。
            dc.SetTextForeground(col(tk.accent_hit));
            dc.DrawText(wMatched, labelEndX, textY);
            labelEndX += hm.x;
            dc.SetFont(rowFont);
            dc.SetTextForeground(col(ink));
            dc.DrawText(wAfter, labelEndX, textY);
            labelEndX += dc.GetTextExtent(wAfter).x;
        } else {
            dc.SetTextForeground(v9 ? RowInk(tk, r.depth, selected) : col(ink));
            dc.DrawText(shown, x, textY);
            labelEndX = x + dc.GetTextExtent(shown).x;
        }
        // 取证：记下**真实落笔的标题起点**（设备像素）。这里的 x 才是画布上那个点，
        // 不是从 depth 推出来的公式值。
        if (row >= 0 && row < static_cast<int>(m_paintX.size())) {
            m_paintX[static_cast<size_t>(row)] = x;
            m_paintDepth[static_cast<size_t>(row)] = r.depth;
            m_paintLabel[static_cast<size_t>(row)] = n.label;
        }

        // 展开/折叠指示：固定在右侧折叠列的 8x8 画盒里，两态同宽同基线，
        // 只换形状（折叠实心 ▸ 5x8 / 展开实心 ▾ 8x5），颜色恒为 55%。
        if (hasKids) {
            const wxRect slot = TriSlot(row);
            const int ty = slot.y + slot.height / 2;
            const int bw = std::max(4, static_cast<int>(std::lround(5 * DpiS())));
            const int bh = std::max(6, static_cast<int>(std::lround(8 * DpiS())));
            dc.SetPen(*wxTRANSPARENT_PEN);
            dc.SetBrush(wxBrush(TriInk(tk)));
            wxPoint tri[3];
            if (n.expanded) {          // ▾ 8x5
                tri[0] = wxPoint(slot.x + (slot.width - bh) / 2, ty - bw / 2);
                tri[1] = wxPoint(slot.x + (slot.width + bh) / 2, ty - bw / 2);
                tri[2] = wxPoint(slot.x + slot.width / 2, ty + bw / 2);
            } else {                   // ▸ 5x8
                tri[0] = wxPoint(slot.x + (slot.width - bw) / 2, ty - bh / 2);
                tri[1] = wxPoint(slot.x + (slot.width + bw) / 2, ty);
                tri[2] = wxPoint(slot.x + (slot.width - bw) / 2, ty + bh / 2);
            }
            dc.DrawPolygon(3, tri);
        }

    }

    // L1（卷）组头吸顶：滚过组头后把「当前卷」钉在列表顶部，只做绘制覆盖，
    // 不进行高与命中（被盖住的那行仍按原坐标收点击）。
    // C19：贴顶行必须与普通行同一套栅格——不画前置编号，标题从 TitleColX() 起；
    // 否则滚过组头时那一行会冒出「1  卷1 …」并比相邻行左移。
    if (!m_rows.empty()) {
        const int topRow = std::clamp(m_top, 0, static_cast<int>(m_rows.size()) - 1);
        int pin = -1;
        for (int row = topRow; row >= 0; --row) {
            // 吸顶只对**有子项**的 L1 行成立：扁平书每行都是 L1，否则会一路吸顶并多画线。
            const toc_model::Row& cr = m_rows[static_cast<size_t>(row)];
            const toc_model::Node& cn = m_model.nodes[static_cast<size_t>(cr.node)];
            if (cr.depth == 0 && !cn.children.empty()) { pin = row; break; }
        }
        if (pin >= 0 && RowTopOf(pin) < listTop) {
            const toc_model::Row& pr = m_rows[static_cast<size_t>(pin)];
            const toc_model::Node& pn = m_model.nodes[static_cast<size_t>(pr.node)];
            const int h = RowHeightAt(pin);
            dc.SetPen(*wxTRANSPARENT_PEN);
            dc.SetBrush(wxBrush(col(tk.window_bg)));
            dc.DrawRectangle(0, listTop, sz.x, h);
            dc.SetFont(RowFont(0));
            const int textY = listTop + (h - dc.GetCharHeight()) / 2;
            dc.SetTextForeground(DepthInk(tk, 0));
            const wxString pinLabel = wxString::FromUTF8(pn.label.c_str());
            const int pinX = TitleColX();
            dc.DrawText(uikit::Ellipsize(dc, pinLabel, std::max(10, titleRight - pinX)), pinX, textY);
            dc.SetPen(*wxTRANSPARENT_PEN);
            dc.SetBrush(wxBrush(col(tk.rule_hairline)));
            dc.DrawRectangle(0, listTop + h, sz.x, 1);
        }
    }

    // 空态（Captain 11:50 / spec 要求）：0 条 → 居中 16 px 标题 + 14 px 说明；
    // 只有 1 条 → 该条下方 28 DIP 处一行 14 px 轻提示（text_muted）。
    if (m_rows.empty() && m_filter.empty()) {
        const wxFont titleFont = RowFont(0);
        const wxFont hintFont = RowFont(2);
        const wxString t1 = wxString::FromUTF8(std::string(lang::tr("ui.toc.empty")).c_str());
        const wxString t2 = wxString::FromUTF8(std::string(lang::tr("ui.toc.empty_hint")).c_str());
        dc.SetFont(titleFont);
        const int w1 = dc.GetTextExtent(t1).x;
        dc.SetFont(hintFont);
        const int w2 = dc.GetTextExtent(t2).x;
        const int cy = ListTop() + std::max(24, (sz.y - ListTop()) / 3);
        dc.SetFont(titleFont);
        dc.SetTextForeground(uikit::Col(tk.text_secondary));
        dc.DrawText(t1, std::max(12, (sz.x - w1) / 2), cy);
        dc.SetFont(hintFont);
        dc.SetTextForeground(uikit::Col(tk.text_muted));
        dc.DrawText(t2, std::max(12, (sz.x - w2) / 2), cy + dc.GetCharHeight() + 8);
        m_truncated.assign(m_rows.size(), false);
    }
    if (m_rows.size() == 1) {
        const wxFont hintFont = RowFont(2);
        dc.SetFont(hintFont);
        dc.SetTextForeground(uikit::Col(tk.text_muted));
        const wxString tip =
            wxString::FromUTF8(std::string(lang::tr("ui.toc.single_hint")).c_str());
        const int yTip = RowTopOf(0) + RowHeightAt(0) + static_cast<int>(std::lround(28 * DpiS()));
        dc.DrawText(tip, TitleColX(), yTip);
    }

    // 过滤后一行都没有：给一句明确空态（否则是一整片空白，看不出是"无匹配"还是"没目录"）。
    if (m_rows.empty() && !m_filter.empty()) {
        const wxString msg =
            wxString::FromUTF8(std::string(lang::tr("ui.toc.filter_none")).c_str());
        dc.SetFont(chapterFont);
        dc.SetTextForeground(col(tk.text_muted));
        const wxSize ext = dc.GetTextExtent(msg);
        dc.DrawText(msg, std::max(padX, (sz.x - ext.x) / 2),
                    listTop + std::max(8, (sz.y - listTop - ext.y) / 2));
    }

    // 全名浮层也裁剪在行区内（贴着过滤框的行向上展开时不会盖住过滤框）。
    // 旧「栏内原位展开两行」叠加层已删除：长标题只有一套揭示路径——右侧多行浮层
    // （决策表 toc_popup_size：320 宽 / 6 行 / 按词折行）。
    dc.DestroyClippingRegion();

    // 自绘细滚动条（仅内容超出时出现）。
    if (BarShown()) {
        const wxRect thumb = ThumbRect();
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.SetBrush(wxBrush(col(tk.track_bg)));
        dc.DrawRectangle(thumb);
    }

    // 右缘 1px 分界线：目录栏与正文阅读区背景接近，若无此线两者视觉上融为一体，
    // 看不出目录栏边界。用主题 border 色画一条贯穿上下的发丝线作为明确分界。
    dc.SetPen(wxPen(col(tk.border), 1));
    dc.DrawLine(sz.x - 1, 0, sz.x - 1, sz.y);

    // v7：过滤框固定在最上层（行区与浮层都已裁剪在它下方）。
    DrawFilterBar(dc);
}

void TocListView::OnDown(wxMouseEvent& e)
{
    SetExpandedRow(-1);   // 点击即收起，避免浮层挡着后续点选
    const wxPoint p = e.GetPosition();
    // v7：点过滤框＝进入输入态（光标落在最近位置由点击换算）。
    if (HeaderIdle() ? (MagnifierHitRect().Contains(p) || FilterRect().Contains(p))
                     : FilterRect().Contains(p)) {
        FocusFilter();
        wxClientDC dc(this);
        dc.SetFont(uikit::FontPx(design_metrics::kFontControl));
        const int pad = std::max(6, Em() / 2);
        const wxString val = m_sink.Value();
        const int local = p.x - FilterRect().x - pad + CaretShift(dc, FilterRect());
        long best = 0;
        for (long i = 0; i <= static_cast<long>(val.length()); ++i) {
            if (dc.GetTextExtent(val.Left(static_cast<size_t>(i))).x <= local) best = i;
        }
        m_sink.SetInsertion(best);
        UpdateSinkCaret();
        Refresh(false);
        return;
    }
    if (BarShown() && BarHitRect().Contains(p)) {
        const wxRect thumb = ThumbRect();
        if (thumb.Contains(p)) {
            m_dragBar = true;
            m_dragOffset = p.y - thumb.y;
            if (!HasCapture()) CaptureMouse();
        } else {
            ScrollTo(m_top + (p.y < thumb.y ? -VisRows() : VisRows()));
        }
        return;
    }

    SetFocus();
    const int row = RowAt(p);
    if (row < 0) return;
    const int node = m_rows[static_cast<size_t>(row)].node;
    const toc_model::Node& n = m_model.nodes[static_cast<size_t>(node)];
    // 右侧折叠列（20 DIP，比 8 DIP 图标宽）：点它只折叠不导航。
    // 标题区与标题后的空白尾不在这一列里，点它们仍是导航（不会误折）。
    if (!n.children.empty() && p.x >= TriColLeft()) {
        ToggleNode(node);
        return;
    }
    if (n.note) return;      // 说明行不可导航
    // 过滤中点列表其他行 = 直接打开那一章并退出过滤（不让读者先 Esc 再点）。
    if (!m_filter.empty()) {
        m_sink.SetValue(wxString());
        SetFilter(std::string());
    }
    SetSelectedNode(node, false);
    if (OnActivate) OnActivate(node);
}

// v6：不再画折叠三角（左边界唯一、标题从 x=10 起排），分组行的折叠交给
// 双击与键盘左右键，单击仍是导航。
void TocListView::OnDClick(wxMouseEvent& e)
{
    const int row = RowAt(e.GetPosition());
    if (row >= 0 && row < static_cast<int>(m_rows.size())) {
        const int node = m_rows[static_cast<size_t>(row)].node;
        if (toc_model::has_children(m_model, node)) {
            ToggleNode(node);
            return;
        }
    }
    e.Skip();
}

void TocListView::OnUp(wxMouseEvent& e)
{
    if (m_dragBar) {
        m_dragBar = false;
        if (HasCapture()) ReleaseMouse();
    }
    e.Skip();
}

void TocListView::OnMotion(wxMouseEvent& e)
{
    const wxPoint p = e.GetPosition();
    if (m_dragBar) {
        const wxRect bar = BarRect();
        const int thumbH = ThumbRect().height;
        const int span = std::max(1, bar.height - thumbH);
        const int rel = std::clamp(p.y - m_dragOffset - bar.y, 0, span);
        ScrollTo(span > 0 ? rel * MaxTop() / span : 0);
        return;
    }
    // 浮层可见且指针落在浮层内：先判它，别把「移进浮层读全名」当成离开目录行。
    if (TipVisible() && m_tipOverlayRect.Contains(p)) {
        e.Skip();
        return;
    }
    const int row = BarShown() && BarHitRect().Contains(p) ? -1 : RowAt(p);
    if (row != m_hover) {
        m_hover = row;
        m_hoverTimer.Stop();
        m_expandRow = -1;                       // 离开即收起
        HideTipOverlay();                        // 换行/移到滚动条/空白：旧浮层立即撤掉
        // `toc_popup_dwell_ms`：同会话首次 400 ms，其后 0 ms（当帧直出）；
        // 隐藏后 500 ms 内重入也算 0 ms。滚动中取消未到点定时器见 ScrollTo。
        if (row >= 0 && row < static_cast<int>(m_truncated.size()) &&
            m_truncated[static_cast<size_t>(row)]) {
            const int dwell = TipDwellMs();
            if (dwell <= 0) {
                wxTimerEvent te(m_hoverTimer.GetId());
                OnHoverTimer(te);
            } else {
                m_hoverTimer.StartOnce(dwell);
            }
        }
        Refresh(false);
    }
    if (row >= 0) {
        const int node = m_rows[static_cast<size_t>(row)].node;
        if (OnHover)
            OnHover(m_model.nodes[static_cast<size_t>(node)].label, ClientToScreen(p));
    } else if (OnLeave) {
        OnLeave();
    }
    e.Skip();
}

void TocListView::OnLeaveWindow(wxMouseEvent&)
{
    if (m_dragBar) return;
    m_hover = -1;
    m_hoverTimer.Stop();
    m_expandRow = -1;
    m_tipHiddenAtMs = TipNowMs();
    if (m_tip.Visible()) ++m_tipHides;
    m_tip.Hide();
    HideTipOverlay();   // 离开目录栏（移到正文/滚动条）：画布上的浮层一并清除
    Refresh(false);
    if (OnLeave) OnLeave();
}

void TocListView::OnWheel(wxMouseEvent& e)
{
    const int step = e.GetWheelRotation() > 0 ? -3 : 3;
    ScrollTo(m_top + step);
}

void TocListView::OnKey(wxKeyEvent& e)
{
    // Esc 分段（决策表）：浮层可见时第一段只收浮层，当前项与滚动位置不动；
    // 没有浮层时把 Esc 交回宿主（第二段才关面板）。
    if (e.GetKeyCode() == WXK_ESCAPE) {
        if (m_tipOverlayActive) {
            HideTipOverlay();
            return;
        }
        e.Skip();
        return;
    }
    switch (e.GetKeyCode()) {
    case WXK_UP:        MoveSelection(-1, false); RevealFocusedTitle(); break;
    case WXK_DOWN:      MoveSelection(+1, false); RevealFocusedTitle(); break;
    case WXK_PAGEUP:    ScrollTo(m_top - VisRows()); RevealFocusedTitle(); break;
    case WXK_PAGEDOWN:  ScrollTo(m_top + VisRows()); RevealFocusedTitle(); break;
    case WXK_HOME:      ScrollTo(0); RevealFocusedTitle(); break;
    case WXK_END:       ScrollTo(MaxTop()); RevealFocusedTitle(); break;
    case WXK_RETURN:
    case WXK_SPACE:     if (m_sel >= 0 && OnActivate) OnActivate(m_sel); break;
    case WXK_LEFT:
        if (m_sel >= 0 && toc_model::has_children(m_model, m_sel) &&
            m_model.nodes[static_cast<size_t>(m_sel)].expanded)
            ToggleNode(m_sel);
        break;
    case WXK_RIGHT:
        if (m_sel >= 0 && toc_model::has_children(m_model, m_sel)) ToggleNode(m_sel);
        break;
    case 'F':
        if (e.ControlDown()) {          // Ctrl+F 直接进入输入态
            FocusFilter();
            break;
        }
        e.Skip();
        return;
    default: {
        // 在列表上直接打字：先进输入态再把这个字符带进去（中文走 IME，先焦点再输入）。
        const int k = e.GetKeyCode();
        if (k >= 32 && k < 127 && !e.ControlDown() && !e.AltDown()) {
            const wxUniChar ch(static_cast<wxChar>(k));
            m_sink.SetValue(m_sink.Value() + wxString(ch));
            FocusFilter();
            break;
        }
        e.Skip();
        return;
    }
    }
}

void TocListView::OnContext(wxContextMenuEvent& e)
{
    if (!OnContextMenu) { e.Skip(); return; }
    const wxPoint raw = e.GetPosition();
    const wxPoint local = raw == wxDefaultPosition ? wxPoint(0, 0) : ScreenToClient(raw);
    int node = NodeAt(local);
    if (node < 0) node = m_sel;
    OnContextMenu(node, ClientToScreen(local));
}
