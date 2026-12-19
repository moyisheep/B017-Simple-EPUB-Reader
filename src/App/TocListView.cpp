// TocListView.cpp —— 目录栏自绘扁平分级列表实现（UI 重设计批 6）。
#include "TocListView.h"

#include <algorithm>

namespace {

constexpr int kMaxRailLevels = 2;   // 左侧细轨最多两级：深层不再靠缩进表达
constexpr int kExpandDelayMs = 400; // 悬浮多久展开全名（滚动时避免闪烁）
constexpr int kExpandMaxLines = 3;  // 浮层最多行数，再多回落到省略号

} // namespace

TocListView::TocListView(wxWindow* parent)
    : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize,
              wxBORDER_NONE | wxWANTS_CHARS)
{
    SetBackgroundStyle(wxBG_STYLE_PAINT);
    m_hoverTimer.SetOwner(this);
    Bind(wxEVT_TIMER, &TocListView::OnHoverTimer, this);
    Bind(wxEVT_PAINT, &TocListView::OnPaint, this);
    Bind(wxEVT_LEFT_DOWN, &TocListView::OnDown, this);
    Bind(wxEVT_LEFT_UP, &TocListView::OnUp, this);
    Bind(wxEVT_MOTION, &TocListView::OnMotion, this);
    Bind(wxEVT_LEAVE_WINDOW, &TocListView::OnLeaveWindow, this);
    Bind(wxEVT_MOUSEWHEEL, &TocListView::OnWheel, this);
    Bind(wxEVT_KEY_DOWN, &TocListView::OnKey, this);
    Bind(wxEVT_CONTEXT_MENU, &TocListView::OnContext, this);
    Bind(wxEVT_SIZE, &TocListView::OnSize, this);
}

void TocListView::SetModel(toc_model::Model model)
{
    m_model = std::move(model);
    m_sel = -1;
    m_hover = -1;
    m_top = 0;
    Relayout();
}

void TocListView::Relayout()
{
    toc_model::visible_rows(m_model, m_rows);
    m_top = std::clamp(m_top, 0, MaxTop());
    if (m_sel >= 0 && toc_model::row_of_node(m_rows, m_sel) < 0) m_sel = -1;
    if (m_hover >= static_cast<int>(m_rows.size())) m_hover = -1;
    m_truncated.assign(m_rows.size(), false);
    SetExpandedRow(-1);
    m_axisStale = true;
    Refresh(false);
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
void TocListView::RebuildAxis(wxDC& dc)
{
    m_axisStale = false;
    m_axis = ColumnAxis{};
    m_numberForm.assign(m_model.nodes.size(), static_cast<int>(toc_model::NumberForm::full));
    if (m_model.nodes.empty()) return;

    const wxFont base = GetFont();
    dc.SetFont(base);
    int maxFull = 0;
    for (const auto& n : m_model.nodes) {
        if (n.number.empty()) continue;   // 说明行无编号，不参与列宽
        maxFull = std::max(maxFull, dc.GetTextExtent(wxString::FromUTF8(n.number.c_str())).x);
    }
    const toc_model::ColumnPlan plan = toc_model::plan_column(maxFull, ContentW(), Em());

    for (size_t i = 0; i < m_model.nodes.size(); ++i) {
        const toc_model::Node& n = m_model.nodes[i];
        if (n.number.empty()) continue;
        const int full = dc.GetTextExtent(wxString::FromUTF8(n.number.c_str())).x;
        const int two = dc.GetTextExtent(wxString::FromUTF8(n.number_short.c_str())).x;
        const int tail = dc.GetTextExtent(wxString::FromUTF8(n.number_tail.c_str())).x;
        m_numberForm[i] = static_cast<int>(toc_model::pick_number_form(plan.width, full, two, tail));
    }

    // 折叠三角列对所有行都保留（叶子行留空），否则有无子项会让编号列错位。
    const int gutter = PadX() + TriZoneW();
    m_axis.column_width = plan.width;
    m_axis.number_end = gutter + plan.width;
    m_axis.title_x = m_axis.number_end + TitleGap();
}

// ---- 悬浮原位展开 ----------------------------------------------------------
void TocListView::SetExpandedRow(int row)
{
    if (m_expandRow == row) return;
    m_expandRow = row;
    if (row >= 0) m_hoverTimer.Stop();
    Refresh(false);
}

void TocListView::OnHoverTimer(wxTimerEvent&)
{
    // 只有真的被截断才展开：完整标签原样可读，浮层只会碍事。
    if (m_hover >= 0 && m_hover < static_cast<int>(m_truncated.size()) &&
        m_truncated[static_cast<size_t>(m_hover)])
        m_expandRow = m_hover;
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

void TocListView::DrawExpandedOverlay(wxDC& dc)
{
    const int row = m_expandRow;
    if (row < 0 || row >= static_cast<int>(m_rows.size())) return;
    if (row < m_top || row >= m_top + VisRows()) return;   // 滚出视口就不再画浮层
    const int node = m_rows[static_cast<size_t>(row)].node;
    if (node < 0 || node >= static_cast<int>(m_model.nodes.size())) return;
    const toc_model::Node& n = m_model.nodes[static_cast<size_t>(node)];
    const wxString label = wxString::FromUTF8(n.label.c_str());
    if (label.empty()) return;

    const theme::ThemeTokens& tk = theme::current();
    wxFont font = GetFont();
    if (!n.children.empty()) font.MakeBold();
    dc.SetFont(font);

    const wxSize sz = GetClientSize();
    const int margin = std::max(4, Em() / 3);
    const int pad = std::max(6, Em() / 2);
    const int lineH = dc.GetCharHeight() + Em() / 4;
    const int maxBoxW = std::max(Em() * 4, sz.x - margin * 2);
    const int fullW = dc.GetTextExtent(label).x;
    const int boxW = std::min(maxBoxW, fullW + pad * 2);
    const std::vector<wxString> lines =
        WrapLabel(dc, label, std::max(Em() * 3, boxW - pad * 2), kExpandMaxLines);
    if (lines.empty()) return;
    const int boxH = pad * 2 + static_cast<int>(lines.size() - 1) * lineH + dc.GetCharHeight();

    // 横向：从原标签起点展开；右边放不下就左移，左边越界就贴边。
    const ColumnAxis axis = Axis();
    int x = axis.title_x - pad;
    if (x + boxW > sz.x - margin) x = sz.x - margin - boxW;
    x = std::max(margin, x);

    // 纵向：默认向下覆盖邻行；靠近栏底时向上展开，保证整块可见。
    const int rowTop = (row - m_top) * RowH();
    int y = rowTop - pad;
    if (y + boxH > sz.y - margin) y = rowTop + RowH() + pad - boxH;
    y = std::clamp(y, margin, std::max(margin, sz.y - margin - boxH));

    dc.SetPen(*wxTRANSPARENT_PEN);
    dc.SetBrush(wxBrush(col(tk.hover_bg)));
    dc.DrawRectangle(x, y, boxW, boxH);
    // 1px 描边把它从面板上分出来（暗色模式下比投影可靠）。
    dc.SetPen(wxPen(col(tk.border), 1));
    dc.SetBrush(*wxTRANSPARENT_BRUSH);
    dc.DrawRectangle(x, y, boxW - 1, boxH - 1);

    dc.SetTextForeground(col(tk.text_primary));
    for (std::size_t i = 0; i < lines.size(); ++i)
        dc.DrawText(lines[i], x + pad, y + pad + static_cast<int>(i) * lineH);
}

int TocListView::ContentW() const
{
    const int w = GetClientSize().GetWidth();
    return std::max(0, w - PadX() * 2 - (BarShown() ? BarW() + 4 : 0));
}

int TocListView::RowAt(const wxPoint& p) const
{
    if (p.y < 0) return -1;
    const int row = m_top + p.y / RowH();
    return row >= 0 && row < static_cast<int>(m_rows.size()) ? row : -1;
}

int TocListView::NodeAt(const wxPoint& p) const
{
    const int row = RowAt(p);
    return row < 0 ? -1 : m_rows[static_cast<size_t>(row)].node;
}

wxRect TocListView::BarRect() const
{
    const wxSize sz = GetClientSize();
    const int w = BarW();
    return wxRect(sz.x - w - 2, 2, w, std::max(1, sz.y - 4));
}

wxRect TocListView::ThumbRect() const
{
    const wxRect bar = BarRect();
    const int rows = static_cast<int>(m_rows.size());
    const int vis = VisRows();
    if (rows <= 0 || vis <= 0) return bar;
    const int thumbH = std::max(24, bar.height * vis / rows);
    const int span = std::max(1, rows - vis);
    const int y = bar.y + (bar.height - thumbH) * m_top / span;
    return wxRect(bar.x, y, bar.width, std::min(thumbH, bar.height));
}

void TocListView::ScrollTo(int top)
{
    m_top = std::clamp(top, 0, MaxTop());
    // 滚动后光标下的行已换成别的条目：收起浮层，避免「浮层属于谁」变得含糊。
    m_hoverTimer.Stop();
    m_expandRow = -1;
    Refresh(false);
}

void TocListView::SetSelectedNode(int node, bool ensureVisible)
{
    const int sel = (node >= 0 && node < static_cast<int>(m_model.nodes.size())) ? node : -1;
    const bool changed = sel != m_sel;
    const int topBefore = m_top;
    m_sel = sel;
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
        toc_model::visible_rows(m_model, m_rows);
        revealed = true;
    }
    const int row = toc_model::row_of_node(m_rows, node);
    if (row < 0) return;
    if (row < m_top) m_top = row;
    else if (row >= m_top + VisRows()) m_top = row - VisRows() + 1;
    m_top = std::clamp(m_top, 0, MaxTop());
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
    m_expandRow = truncated ? row : -1;
    Refresh(false);
    if (activate && OnActivate) OnActivate(node);
}

void TocListView::OnSize(wxSizeEvent& e)
{
    m_top = std::clamp(m_top, 0, MaxTop());
    m_axisStale = true;   // 可用宽变了，每级轴宽与降级判定要重算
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

    const int rowH = RowH();
    const int vis = VisRows();
    const int padX = PadX();
    const int railGap = static_cast<int>(10 * DpiS());   // 细轨间距沿用原有表达
    const int triW = TriZoneW();
    const int availW = ContentW();

    if (m_axisStale) RebuildAxis(dc);
    if (m_truncated.size() != m_rows.size()) m_truncated.assign(m_rows.size(), false);

    wxFont baseFont = GetFont();
    wxFont boldFont = baseFont;
    boldFont.MakeBold();

    for (int i = 0; i < vis; ++i) {
        const int row = m_top + i;
        if (row >= static_cast<int>(m_rows.size())) break;
        const toc_model::Row& r = m_rows[static_cast<size_t>(row)];
        if (r.node < 0 || r.node >= static_cast<int>(m_model.nodes.size())) continue;
        const toc_model::Node& n = m_model.nodes[static_cast<size_t>(r.node)];
        const int y = i * rowH;
        const bool selected = r.node == m_sel;
        const bool group = !n.children.empty();

        if (selected) {
            dc.SetPen(*wxTRANSPARENT_PEN);
            dc.SetBrush(wxBrush(col(tk.accent_soft)));
            dc.DrawRectangle(0, y, sz.x, rowH);
            dc.SetBrush(wxBrush(col(tk.accent)));
            dc.DrawRectangle(0, y, 2, rowH);
        } else if (row == m_hover) {
            dc.SetPen(*wxTRANSPARENT_PEN);
            dc.SetBrush(wxBrush(col(tk.hover_bg)));
            dc.DrawRectangle(0, y, sz.x, rowH);
        }

        // 左侧细轨：最多两级（沿用已有表达，不改视觉），连续贯穿行高。
        const int levels = std::min(r.depth, kMaxRailLevels);
        dc.SetPen(wxPen(col(tk.border), 1));
        for (int l = 0; l < levels; ++l) {
            const int x = padX + l * railGap;
            dc.DrawLine(x, y, x, y + rowH);
        }

        const ColumnAxis axis = Axis();
        // 三角列紧贴编号列左侧；叶子行同位置留空，保证任意层级编号左边缘一致。
        const int triX = axis.number_end - axis.column_width - triW;

        // 折叠三角（仅分组行）：自绘小三角，避免依赖平台树控件。
        if (group) {
            const int cx = triX + triW / 2;
            const int cy = y + rowH / 2;
            const int half = std::max(3, triW / 4);
            dc.SetPen(*wxTRANSPARENT_PEN);
            dc.SetBrush(wxBrush(col(tk.text_secondary)));
            wxPoint tri[3];
            if (n.expanded) {
                tri[0] = wxPoint(cx - half, cy - half / 2);
                tri[1] = wxPoint(cx + half, cy - half / 2);
                tri[2] = wxPoint(cx, cy + half);
            } else {
                tri[0] = wxPoint(cx - half / 2, cy - half);
                tri[1] = wxPoint(cx + half, cy);
                tri[2] = wxPoint(cx - half / 2, cy + half);
            }
            dc.DrawPolygon(3, tri);
        }

        dc.SetFont(baseFont);
        const int textH = dc.GetCharHeight();
        const int textY = y + (rowH - textH) / 2;

        // 层级编号（次要色）：右对齐到全书轴线，位数不同的编号右边缘仍成一条直线。
        const std::string& number = [&]() -> const std::string& {
            switch (static_cast<toc_model::NumberForm>(m_numberForm[r.node])) {
            case toc_model::NumberForm::two_segments: return n.number_short;
            case toc_model::NumberForm::tail:         return n.number_tail;
            default:                                  return n.number;
            }
        }();
        if (!number.empty()) {
            const wxString num = wxString::FromUTF8(number.c_str());
            dc.SetTextForeground(col(tk.text_secondary));
            dc.DrawText(num, axis.number_end - dc.GetTextExtent(num).x, textY);
        }

        // 标签：分组行加粗；从轴线右侧固定间距起排，可用宽不足时尾部省略。
        dc.SetFont(group ? boldFont : baseFont);
        const wxString label = wxString::FromUTF8(n.label.c_str());
        wxString shown = label;
        const int room = std::max(0, padX + availW - axis.title_x);
        while (shown.length() > 1 && dc.GetTextExtent(shown + wxT("…")).x > room)
            shown.RemoveLast();
        if (shown != label) shown += wxT("…");
        m_truncated[static_cast<size_t>(row)] = shown != label;
        dc.SetTextForeground(col(n.note ? tk.text_secondary : tk.text_primary));
        dc.DrawText(shown, axis.title_x, textY);

        // 仅分组行底部 hairline。
        if (group) {
            dc.SetPen(wxPen(col(tk.border), 1));
            dc.DrawLine(0, y + rowH - 1, sz.x, y + rowH - 1);
        }
    }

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

    // 全名浮层最后画：覆盖邻行，压住滚动条与分界线，位置以本行原位置为锚。
    if (m_expandRow >= 0) DrawExpandedOverlay(dc);
}

void TocListView::OnDown(wxMouseEvent& e)
{
    SetExpandedRow(-1);   // 点击即收起，避免浮层挡着后续点选
    const wxPoint p = e.GetPosition();
    if (BarShown() && BarRect().Contains(p)) {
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
    // 三角列紧贴编号列左侧，位置与绘制同口径（单轴，与层级无关）。
    const int triX = PadX();
    if (!n.children.empty() && p.x >= triX - 2 && p.x <= triX + TriZoneW()) {
        ToggleNode(node);   // 三角区只折叠/展开，不导航
        return;
    }
    if (n.note) return;      // 说明行不可导航
    SetSelectedNode(node, false);
    if (OnActivate) OnActivate(node);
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
    const int row = BarShown() && BarRect().Contains(p) ? -1 : RowAt(p);
    if (row != m_hover) {
        m_hover = row;
        m_hoverTimer.Stop();
        m_expandRow = -1;                       // 离开即收起
        if (row >= 0 && row < static_cast<int>(m_truncated.size()) &&
            m_truncated[static_cast<size_t>(row)])
            m_hoverTimer.StartOnce(kExpandDelayMs);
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
    switch (e.GetKeyCode()) {
    case WXK_UP:        MoveSelection(-1, false); break;
    case WXK_DOWN:      MoveSelection(+1, false); break;
    case WXK_PAGEUP:    ScrollTo(m_top - VisRows()); break;
    case WXK_PAGEDOWN:  ScrollTo(m_top + VisRows()); break;
    case WXK_HOME:      ScrollTo(0); break;
    case WXK_END:       ScrollTo(MaxTop()); break;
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
    default: e.Skip(); return;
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
