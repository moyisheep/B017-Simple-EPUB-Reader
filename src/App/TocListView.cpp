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

namespace {
// 分组行（卷/篇）用衬线族表达「书卷气」，章与节保持无衬线。按可用性顺序挑，
// 一个都找不到就退回面板默认族（宁可无衬线，也不要字体回退到方框）。
const wxString& SerifFace()
{
    static wxString face;
    static bool probed = false;
    if (!probed) {
        probed = true;
        const wxString want[] = {wxT("Source Han Serif SC"), wxT("Noto Serif CJK SC"), wxT("SimSun"),
                                 wxT("STSong"), wxT("STIX Two Text")};
        wxFontEnumerator enumerator;   // GetFacenames 在这个 wx 版本是非静态成员
        const wxArrayString have = enumerator.GetFacenames();
        for (const wxString& w : want) {
            for (const wxString& h : have) {
                if (h.IsSameAs(w, false)) { face = h; break; }
            }
            if (!face.empty()) break;
        }
    }
    return face;
}
}  // namespace

wxFont TocListView::SerifFont(int px) const
{
    wxFont font = GetFont();
    font.SetPixelSize(wxSize(0, std::max(10, static_cast<int>(px * DpiS()))));
    const wxString& face = SerifFace();
    if (!face.empty()) font.SetFaceName(face);
    return font;
}

wxFont TocListView::TierFont(int depth, bool group) const
{
    // 变体 A 度量：卷 15 / 篇 15 / 章 14 / 节 13（DIP × DPI 缩放）。
    // 字重只有两档：篇 bold，其余 regular（软光栅 faux bold 会糊，Team 定稿）。
    if (group) {
        // 卷/篇用衬线族 + 0.06em 字距（SIMP-17 建议的「书卷气」，Team 定稿）。
        // **分组一律 regular**：用户明确否掉「分组加粗」——一级标题下带子标题时
        // 会变成「目录一整片都是加粗文字」。卷与篇靠衬线、字距、灰度与行高区分。
        return SerifFont(15);
    }
    wxFont font = GetFont();
    font.SetPixelSize(wxSize(0, std::max(10, static_cast<int>((depth >= 2 ? 13 : 14) * DpiS()))));
    return font;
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
    if (row < 0 || row >= static_cast<int>(m_rows.size())) {
        m_tip.Hide();
        m_tipShown = false;
        Refresh(false);
        return;
    }
    // 悬浮全名提示：单行、可横向延伸出目录栏（用户定稿，不做多行浮层）。
    const toc_model::Row& r = m_rows[static_cast<size_t>(row)];
    if (r.node < 0 || r.node >= static_cast<int>(m_model.nodes.size())) {
        m_tip.Hide();
        m_tipShown = false;
        Refresh(false);
        return;
    }
    const toc_model::Node& n = m_model.nodes[static_cast<size_t>(r.node)];
    const bool group = !n.children.empty() && r.depth == 0;
    const wxFont font = TierFont(r.depth, group);
    const theme::ThemeTokens& tk = theme::current();
    const wxString prefix = wxString::FromUTF8(toc_model::inline_prefix(n).c_str());
    const wxString text = prefix.empty() ? wxString::FromUTF8(n.label.c_str())
                                         : prefix + wxT(" ") + wxString::FromUTF8(n.label.c_str());
    // 锚点 = 标题行内起点（编号并入标题行，所以跟着标题一起画），纵向取该行顶部。
    // band 高度对齐正文行距网格：从行顶取「整数个正文行高」，被压住的行整行隐身，
    // 不从字身中间穿过（那会看起来像两层字被切开）。行距未知时退化为行高。
    int bandH = RowH();
    if (m_bodyLinePx > 0) bandH = ((RowH() + m_bodyLinePx - 1) / m_bodyLinePx) * m_bodyLinePx;
    // 宽度按完整标题实测（用户定稿：不许有文字之后的空白拖尾），下限取目录栏行宽。
    const int minWidth = std::max(8, GetClientSize().x - m_axis.title_x);
    const wxPoint client(m_axis.title_x, (row - m_top) * RowH());
    m_tip.Show(this, text, font, col(tk.window_bg), col(tk.border),
               group ? col(tk.text_secondary) : col(tk.text_primary), ClientToScreen(client), bandH,
               minWidth);
    m_tipShown = m_tip.Visible();
    Refresh(false);
}

void TocListView::OnHoverTimer(wxTimerEvent&)
{
    // 只有真的被截断才展开：完整标签原样可读，浮层只会碍事。
    if (m_hover >= 0 && m_hover < static_cast<int>(m_truncated.size()) &&
        m_truncated[static_cast<size_t>(m_hover)])
        SetExpandedRow(m_hover);
}


// 取证：把「目录行区 + 阅读区底 + 悬浮覆盖层」合成到一张离屏位图并保存。
//
// 画布取整个客户区宽度（左段目录面板、右段用正文底色填充），这样「band 右缘落在
// 客户区右缘 − 8dip」与「下缘发丝线连续」在图上就是可见的，而不是只有几何断言。
// 同时做一条硬断言：band 右边界与目标值的差 > 1px 就返回 false（脚本据此判 FAIL）。
bool TocListView::SaveHoverProbe(const std::string& path, std::string* diag)
{
    const wxSize panel = GetClientSize();
    if (panel.x <= 0 || panel.y <= 0) return false;
    wxWindow* top = wxGetTopLevelParent(this);
    const int canvasW = top && top->GetClientSize().x > panel.x ? top->GetClientSize().x : panel.x;
    const int canvasH = panel.y;

    wxBitmap bmp(canvasW, canvasH);
    {
        wxMemoryDC mem;
        mem.SelectObject(bmp);
        PaintRows(mem);   // 会先用面板底色铺满整幅
        if (canvasW > panel.x) {
            const Color4F& bg = theme::current().content_bg;
            mem.SetPen(*wxTRANSPARENT_PEN);
            mem.SetBrush(wxBrush(wxColour(static_cast<unsigned char>(std::clamp(bg.r, 0.0f, 1.0f) * 255.0f),
                                         static_cast<unsigned char>(std::clamp(bg.g, 0.0f, 1.0f) * 255.0f),
                                         static_cast<unsigned char>(std::clamp(bg.b, 0.0f, 1.0f) * 255.0f))));
            mem.DrawRectangle(panel.x, 0, canvasW - panel.x, canvasH);
        }
        mem.SelectObject(wxNullBitmap);
    }

    bool ok = true;
    std::string note = "no_band";
    const wxRect screenRect = m_tip.ScreenRect();
    const wxPoint at = screenRect.GetTopLeft() - ClientToScreen(wxPoint(0, 0));
    if (m_tip.Visible() && screenRect.width > 0) {
        const theme::ThemeTokens& tk = theme::current();
        wxMemoryDC mem;
        mem.SelectObject(bmp);
        mem.SetPen(*wxTRANSPARENT_PEN);
        mem.SetBrush(wxBrush(col(tk.window_bg)));
        mem.DrawRectangle(at.x, at.y, screenRect.width, screenRect.height);
        // 文字位置与覆盖窗一致（行宽下限生效时居中，否则左内边距 8px）。
        const int pad = m_tip.PadPx();
        const int textW = m_tip.TextWidth();
        const int textX = screenRect.width > textW + pad * 2 ? (screenRect.width - textW) / 2 : pad;
        mem.SetPen(wxPen(col(tk.border), 1));
        mem.DrawLine(at.x + screenRect.width - 1, at.y, at.x + screenRect.width - 1,
                     at.y + screenRect.height - 1);
        mem.DrawLine(at.x, at.y + screenRect.height - 1, at.x + screenRect.width - 1,
                     at.y + screenRect.height - 1);
        mem.SetFont(m_tip.Font());
        mem.SetTextForeground(col(tk.text_primary));
        mem.DrawText(m_tip.Text(), at.x + textX, at.y + (screenRect.height - mem.GetCharHeight()) / 2);
        mem.SelectObject(wxNullBitmap);
        // 断言（用户定稿）：文字结束后到 band 右缘必须是 8~9px，不许出现空白拖尾。
        const int bandRight = at.x + screenRect.width;
        const int textRight = at.x + textX + textW;
        const int gap = bandRight - textRight;
        ok = gap >= 8 && gap <= 9;
        note = "band_right=" + std::to_string(bandRight) + " text_right=" + std::to_string(textRight) +
               " gap=" + std::to_string(gap) + (ok ? " PASS" : " FAIL") +
               " band_h=" + std::to_string(screenRect.height) + " canvas=" + std::to_string(canvasW) +
               "x" + std::to_string(canvasH);
    }
    if (diag) *diag = note;
    const bool saved = bmp.SaveFile(wxString::FromUTF8(path.c_str()), wxBITMAP_TYPE_PNG);
    return saved && ok;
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
    m_tip.Hide();
    m_tipShown = false;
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
    PaintRows(dc);
}

// 行区绘制本体：抽出来是为了让取证能把它画进离屏位图（本机桌面级抓图不可用，
// 只有控件内/离屏 Blit 可靠）。
void TocListView::PaintRows(wxDC& dc)
{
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

    const int titleMaxX = std::max(padX + Em() * 3, titleRight);
    // 常态截断右缘：标题吃满整栏（不含滚动条留白）。悬浮全名由 TocHoverTip 横向延伸显示。
    const int baseRight = titleRight;

    // 注意：这里**不能**把 m_tipShown 清零——覆盖层是独立顶层窗口，重绘行区不会让它消失；
    // 清零会让「提示窗是否可见」的取证读数永远为 0（曾经因此误判「窗口没显示」）。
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

        // 当前章不再用整行色块（会把视线钉在目录上）：只留左侧 2px 竖条 + 主色文字。
        if (row == m_hover) {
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

        dc.SetFont(TierFont(r.depth, group));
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

        // 标题：吃满整栏（右列已删）；被截断的行悬浮时由 TocHoverTip 单行横向延伸显示全名。
        const wxString label = wxString::FromUTF8(n.label.c_str());
        wxString shown = label;
        // 分组行的三角跟在文字之后（左边界仍是 x=10），所以先给它让出宽度。
        const bool hasKids = !n.children.empty();
        const int triW = hasKids ? std::max(8, static_cast<int>(10 * DpiS())) : 0;
        // 截断只按常态右缘量：悬浮全名交给横向延伸的提示窗（TocHoverTip），不再行内放宽。
        const int rowRight = baseRight;
        const int room = std::max(0, rowRight - x - (hasKids ? triW + 4 : 0));
        const bool fullFits = dc.GetTextExtent(label).x <= room;
        if (!fullFits) {
            while (shown.length() > 1 && dc.GetTextExtent(shown + wxT("…")).x > room)
                shown.RemoveLast();
            if (shown != label) shown += wxT("…");
        }
        m_truncated[static_cast<size_t>(row)] = shown != label;

        // 灰度分档：卷/篇 = ink2，章 = ink1，节 = ink3；当前章一律主色（强调只靠竖条）。
        const auto& ink = selected ? tk.text_primary
                          : group  ? tk.text_secondary
                          : n.note ? tk.text_secondary
                                   : (r.depth >= 2 ? tk.text_muted : tk.text_primary);
        dc.SetTextForeground(col(ink));
        if (group) {
            // 0.06em 字距：wxDC 没有 letter-spacing，逐字推进（组行数量少，成本可忽略）。
            const int track = std::max(1, static_cast<int>(15 * DpiS() * 0.06));
            int cx = x;
            for (size_t k = 0; k < shown.length(); ++k) {
                const wxString one = shown.Mid(k, 1);
                dc.DrawText(one, cx, textY);
                cx += dc.GetTextExtent(one).x + track;
            }
        } else {
            dc.DrawText(shown, x, textY);
        }

        // 展开/折叠指示：小三角紧跟在标题文字之后、页码之前（v1 左边界不受影响）。
        if (hasKids) {
            const int track = group ? std::max(1, static_cast<int>(15 * DpiS() * 0.06)) : 0;
            const int textW = dc.GetTextExtent(shown).x + (group ? track * static_cast<int>(shown.length()) : 0);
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

    // 悬浮全名由 TocHoverTip 覆盖窗显示（可延伸到文档区），这里不再画多行浮层。
}

void TocListView::OnDown(wxMouseEvent& e)
{
    m_tip.Hide();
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
        SetExpandedRow(-1);                     // 离开即收起（走统一入口才会关覆盖层）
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
    m_tip.Hide();
    m_tipShown = false;
    Refresh(false);
    if (OnLeave) OnLeave();
}

void TocListView::OnWheel(wxMouseEvent& e)
{
    m_tip.Hide();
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
