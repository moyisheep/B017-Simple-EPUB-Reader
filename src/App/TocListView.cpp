// TocListView.cpp —— 目录栏自绘扁平分级列表实现（UI 重设计批 6）。
#include "TocListView.h"

#include <algorithm>

namespace {

constexpr int kMaxRailLevels = 2;   // 左侧细轨最多两级：深层不再靠缩进表达

} // namespace

TocListView::TocListView(wxWindow* parent)
    : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize,
              wxBORDER_NONE | wxWANTS_CHARS)
{
    SetBackgroundStyle(wxBG_STYLE_PAINT);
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
    Refresh(false);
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
    if (activate && OnActivate) OnActivate(node);
}

void TocListView::OnSize(wxSizeEvent& e)
{
    m_top = std::clamp(m_top, 0, MaxTop());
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
    const int railGap = RailGap();
    const int triW = TriZoneW();
    const int availW = ContentW();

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

        // 左侧细轨：最多两级，连续贯穿行高。
        const int levels = std::min(r.depth, kMaxRailLevels);
        dc.SetPen(wxPen(col(tk.border), 1));
        for (int l = 0; l < levels; ++l) {
            const int x = padX + l * railGap;
            dc.DrawLine(x, y, x, y + rowH);
        }

        int x = padX + levels * railGap + 4;

        // 折叠三角（仅分组行）：自绘小三角，避免依赖平台树控件。
        if (group) {
            const int cx = x + triW / 2 - 2;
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
        x += triW;

        dc.SetFont(baseFont);
        const int textH = dc.GetCharHeight();
        const int textY = y + (rowH - textH) / 2;

        // 层级编号（次要色）。
        if (!n.number.empty()) {
            const wxString num = wxString::FromUTF8(n.number.c_str());
            dc.SetTextForeground(col(tk.text_secondary));
            dc.DrawText(num, x, textY);
            x += dc.GetTextExtent(num).x + 6;
        }

        // 标签：分组行加粗；可用宽不足时尾部省略。
        dc.SetFont(group ? boldFont : baseFont);
        const wxString label = wxString::FromUTF8(n.label.c_str());
        wxString shown = label;
        const int room = std::max(0, padX + availW - x);
        while (shown.length() > 1 && dc.GetTextExtent(shown + wxT("…")).x > room)
            shown.RemoveLast();
        if (shown != label) shown += wxT("…");
        dc.SetTextForeground(col(n.note ? tk.text_secondary : tk.text_primary));
        dc.DrawText(shown, x, textY);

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
}

void TocListView::OnDown(wxMouseEvent& e)
{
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
    const int levels = std::min(n.depth, kMaxRailLevels);
    const int triX = PadX() + levels * RailGap() + 4;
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
