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
    // 右列（页码/百分比）已按用户定稿去掉：标题吃满可用宽，右内边距只留滚动条空位。
    const int titleRight = std::max(padX, sz.x - RightPad());

    if (m_axisStale) RebuildAxis(dc);
    if (m_truncated.size() != m_rows.size()) m_truncated.assign(m_rows.size(), false);

    wxFont chapterFont = GetFont();
    wxFont groupFont = chapterFont;
    groupFont.SetPixelSize(wxSize(0, std::max(9, static_cast<int>(Em() * 0.85 + 0.5))));
    groupFont.MakeBold();
    wxFont chapterSelFont = chapterFont;
    chapterSelFont.MakeBold();
    const int titleMaxX = std::max(padX + Em() * 3, titleRight);
    // 同行展开的两个右缘（用户定稿：悬浮全名在同一行向右延伸，而不是弹浮层盖邻行）：
    // 常态按 baseRight 截断（留 3em 余量），悬浮时放宽到 expandedRight（含原右内边距，
    // 只避开滚动条）。若整行宽也放不下，才退回 DrawExpandedOverlay 的多行浮层。
    const int expandedRight = std::max(
        titleRight, sz.x - (BarShown() ? BarW() + static_cast<int>(6 * DpiS()) : static_cast<int>(6 * DpiS())));
    const int baseRight = std::max(padX + Em() * 3, titleRight - Em() * 3);

    m_sameLineExpanded = false;
    for (int i = 0; i < vis; ++i) {
        const int row = m_top + i;
        if (row >= static_cast<int>(m_rows.size())) break;
        const toc_model::Row& r = m_rows[static_cast<size_t>(row)];
        if (r.node < 0 || r.node >= static_cast<int>(m_model.nodes.size())) continue;
        const toc_model::Node& n = m_model.nodes[static_cast<size_t>(r.node)];
        const int y = i * rowH;
        const bool selected = r.node == m_sel;
        // 卷行 = 顶级分组行：小字重600 + 第三档灰度，上方 1px 分隔线（不进滚动条留白）。
        const bool group = !n.children.empty() && r.depth == 0;

        if (selected) {
            dc.SetPen(*wxTRANSPARENT_PEN);
            dc.SetBrush(wxBrush(col(tk.accent_soft)));
            dc.DrawRectangle(0, y, sz.x, rowH);
        } else if (row == m_hover) {
            dc.SetPen(*wxTRANSPARENT_PEN);
            dc.SetBrush(wxBrush(col(tk.hover_bg)));
            dc.DrawRectangle(0, y, sz.x, rowH);
        }

        if (group && row > m_top) {
            dc.SetPen(wxPen(col(tk.border), 1));
            dc.DrawLine(padX, y, titleRight, y);
        } else if (group && row == 0) {
            dc.SetPen(wxPen(col(tk.border), 1));
            dc.DrawLine(padX, y, titleRight, y);
        }

        // 当前章：左侧 2px 竖条（x=4，上下内缩 7）。
        if (selected) {
            dc.SetPen(*wxTRANSPARENT_PEN);
            dc.SetBrush(wxBrush(col(tk.accent)));
            dc.DrawRectangle(static_cast<int>(4 * DpiS()), y + 7, std::max(2, static_cast<int>(2 * DpiS())),
                             std::max(2, rowH - 14));
        }

        dc.SetFont(group ? groupFont : (selected ? chapterSelFont : chapterFont));
        const int textH = dc.GetCharHeight();
        const int textY = y + (rowH - textH) / 2;

        // 层级编号并入标题行（不单列）：标签自带编号时不重复画。
        int x = padX;
        const std::string prefix = toc_model::inline_prefix(n);
        dc.SetTextForeground(col(tk.text_muted));
        if (!prefix.empty()) {
            const wxString pre = wxString::FromUTF8(prefix.c_str());
            dc.DrawText(pre, x, textY);
            x += dc.GetTextExtent(pre).x + std::max(2, Em() / 3);
        }

        // 标题：截断在页码前，页码位置不受影响；三级（深度≥2）用第三档灰度。
        dc.SetFont(group ? groupFont : (selected ? chapterSelFont : chapterFont));
        const wxString label = wxString::FromUTF8(n.label.c_str());
        // 同行扩展（用户定稿：悬浮全名应在同一行向右延伸，而不是弹浮层盖住邻行）：
        // 全名放得进「标题起点 → 整行右缘」时就地画满，行高不变；
        // 放不下才退回多行浮层（DrawExpandedOverlay），保证极长标题仍能看到全名。
        wxString shown = label;
        // 分组行的三角跟在文字之后（左边界仍是 x=10），所以先给它让出宽度。
        const bool hasKids = !n.children.empty();
        const int triW = hasKids ? std::max(8, static_cast<int>(10 * DpiS())) : 0;
        // 悬浮行用放宽后的右缘量，其余行用常态右缘：同一条判据同时决定「截不截断」，
        // 否则常态截断宽度等于展开宽度，同行展开永远命中不了（只会走浮层）。
        const int rowRight = (row == m_expandRow) ? std::max(expandedRight, baseRight) : baseRight;
        const int room = std::max(0, rowRight - x - (hasKids ? triW + 4 : 0));
        const bool fullFits = dc.GetTextExtent(label).x <= room;
        const bool sameLine = row == m_expandRow && fullFits;
        if (sameLine) m_sameLineExpanded = true;
        if (!fullFits) {
            while (shown.length() > 1 && dc.GetTextExtent(shown + wxT("…")).x > room)
                shown.RemoveLast();
            if (shown != label) shown += wxT("…");
        }
        m_truncated[static_cast<size_t>(row)] = shown != label;

        const auto& ink = group   ? tk.text_muted
                                      : n.note ? tk.text_secondary
                                      : (r.depth >= 2 ? tk.text_secondary : tk.text_primary);
        dc.SetTextForeground(col(ink));
        dc.DrawText(shown, x, textY);

        // 展开/折叠指示：小三角紧跟在标题文字之后、页码之前（v1 左边界不受影响）。
        if (hasKids) {
            const int textW = dc.GetTextExtent(shown).x;
            const int tx = std::min(x + textW + 4, rowRight - triW);
            const int ty = y + rowH / 2;
            const int half = std::max(2, triW / 3);
            dc.SetPen(*wxTRANSPARENT_PEN);
            dc.SetBrush(wxBrush(col(tk.text_muted)));
            wxPoint tri[3];
            if (n.expanded) {          // ▾
                tri[0] = wxPoint(tx, ty - half / 2);
                tri[1] = wxPoint(tx + triW, ty - half / 2);
                tri[2] = wxPoint(tx + triW / 2, ty + half);
            } else {                   // ▸
                tri[0] = wxPoint(tx + 1, ty - half);
                tri[1] = wxPoint(tx + 1 + half, ty);
                tri[2] = wxPoint(tx + 1, ty + half);
            }
            dc.DrawPolygon(3, tri);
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
    // 同行已经把全名画出来了就不再叠浮层；只有「整行宽也放不下」才走兜底浮层。
    if (m_expandRow >= 0 && !m_sameLineExpanded) DrawExpandedOverlay(dc);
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
    if (n.note) return;      // 说明行不可导航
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
