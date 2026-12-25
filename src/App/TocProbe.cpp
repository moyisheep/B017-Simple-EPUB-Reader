// TocProbe.cpp —— 目录栏的取证探针（Probe* / Verify* / RowPaint*，测试钩子用）。
// 从 TocListView.cpp 拆出；行为与原来一致。
#include "TocListView.h"
#include "Draw.h"
#include "DesignMetrics.h"
#include "../Core/Theme.h"
#include "../Widgets/Widgets.h"
#include "../Widgets/ScreenCoords.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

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
widgets::Rect TocListView::TipScreenRectForProbe() const
{
    return m_tipOverlayActive ? widgets::Rect(to_screen(this, m_tipOverlayRect.top_left()),
                                        m_tipOverlayRect.size())
                              : m_tip.ScreenRect();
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
    invalidate();
}
bool TocListView::SaveHoverProbe(const std::string& path, std::string* diag)
{
    const widgets::Size panel = client_size();
    if (panel.x <= 0 || panel.y <= 0) return false;
    const widgets::Rect sr = m_tip.ScreenRect();
    if (!m_tip.Visible() || sr.width <= 0) {
        if (diag) *diag = "no_band";
        return false;
    }

    const widgets::Point origin = to_screen(this, widgets::Point(0, 0));
    const widgets::Point at(sr.x - origin.x, sr.y - origin.y);   // 覆盖窗左上角（控件内 DIP 坐标）
    const int canvasW = std::max(panel.x, at.x + sr.width + 16);
    const double scale = plat::ui_scale_factor() > 0 ? plat::ui_scale_factor() : 1.0;
    const int devW = static_cast<int>(std::lround(canvasW * scale));
    const int devH = static_cast<int>(std::lround(panel.y * scale));
    SDL_Surface* surf = SDL_CreateSurface(devW, devH, SDL_PIXELFORMAT_RGBA32);
    if (!surf) return false;
    widgets::Canvas canvas(surf, scale);
    for (int i = 0; i < 3; ++i) {
        invalidate();
        invalidate_now();
        widgets::App::instance().yield();
        SDL_Delay(20);
    }
    on_paint(canvas);
    if (canvasW > panel.x) {
        const Color4F& bg = theme::current().content_bg;
        canvas.set_brush(widgets::rgb(
            static_cast<unsigned char>(std::clamp(bg.r, 0.0f, 1.0f) * 255.0f),
            static_cast<unsigned char>(std::clamp(bg.g, 0.0f, 1.0f) * 255.0f),
            static_cast<unsigned char>(std::clamp(bg.b, 0.0f, 1.0f) * 255.0f)));
        canvas.fill_rect(widgets::Rect(panel.x, 0, canvasW - panel.x, panel.y));
    }

    const theme::ThemeTokens& tk = theme::current();
    const int padLeft = m_tip.PadPx();
    const int textX = at.x + padLeft;
    const std::wstring text = m_tip.Text();
    int textW = 0;
    int charH = 0;
    int textY = at.y;
    {
        canvas.set_font(m_tip.Font());
        textW = canvas.measure_text(text).x;
        charH = canvas.measure_text(L"\u4e2d").y;
        textY = at.y + (sr.height - charH) / 2;
        // 合成 band：与 TocHoverTip 同口径（左内边距 8、垂直居中、右下各 1px 发丝线）。
        canvas.set_brush(col(tk.window_bg));
        canvas.fill_rect(widgets::Rect(at.x, at.y, sr.width, sr.height));
        canvas.set_text_color(col(tk.text_primary));
        canvas.draw_text(text, textX, textY);
        canvas.set_pen(col(tk.border), 1);
        canvas.line(at.x + sr.width - 1, at.y, at.x + sr.width - 1, at.y + sr.height - 1);
        canvas.line(at.x, at.y + sr.height - 1, at.x + sr.width - 1, at.y + sr.height - 1);
    }
    canvas.present(surf);

    // 判据 3：覆盖区内除 band 自身文字外不得有残留墨迹（发丝线内缩 2px 排除）。
    const int iw = devW;
    const int ih = devH;
    std::vector<unsigned char> rgb(static_cast<size_t>(iw) * static_cast<size_t>(ih) * 3);
    SDL_ConvertPixels(iw, ih, surf->format, surf->pixels, surf->pitch,
                      SDL_PIXELFORMAT_RGB24, rgb.data(), iw * 3);
    const unsigned char* px = rgb.data();
    const int bgR = col(tk.window_bg).r;
    const int bgG = col(tk.window_bg).g;
    const int bgB = col(tk.window_bg).b;
    int stray = 0;
    int textInk = 0;
    int inkRightDev = -1;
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

    const int floorW = std::max(8, panel.x - PadX());
    const int inkRightDip = inkRightDev >= 0 ? static_cast<int>(std::lround(inkRightDev / scale)) : (textX + textW - 1);
    const int gap = (at.x + sr.width) - (inkRightDip + 1);
    const bool textDriven = m_tip.TextWidth() + padLeft * 2 > floorW;
    const bool gapOk = textDriven ? (gap >= 8 && gap <= 9) : (sr.width == floorW && gap >= 8);
    const bool sizeOk = m_tip.RequestedW() == sr.width && m_tip.FrameClientW() == sr.width;
    widgets::Rect screenRect(0, 0, 0, 0);
    {
        widgets::Rect bounds;
        SDL_Window* win = sdl_window();
        const SDL_DisplayID disp = win ? SDL_GetDisplayForWindow(win) : SDL_GetPrimaryDisplay();
        if (widgets::display_bounds_dip(disp, &bounds))
            screenRect = bounds;
    }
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
                " tip_len=" + std::to_string(m_tip.Text().size()) + " tip_tail=" + [&] {
                    char buf[24];
                    const std::wstring& t = m_tip.Text();
                    const size_t n = t.size();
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
    widgets::Image outImg(devW, devH);
    bool saved = outImg.ok() && SDL_ConvertPixels(iw, ih, surf->format, surf->pixels, surf->pitch,
                                                  SDL_PIXELFORMAT_RGB24, outImg.data(), iw * 3);
    SDL_DestroySurface(surf);
    if (saved) saved = outImg.save_png(path);
    return saved && gapOk && sizeOk && widthLimOk && stray == 0 && textInk > 0;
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
    widgets::Canvas& dc = scratch_canvas();
    std::string out;
    out += "pad_x=" + std::to_string(PadX()) + " title_x=" + std::to_string(TitleColX()) +
           " list_top=" + std::to_string(ListTop()) + " numbering=none\n";
    const int end = std::min(VisibleEnd(), static_cast<int>(m_rows.size()));
    for (int row = m_top; row < end; ++row) {
        const toc_model::Row& r = m_rows[static_cast<size_t>(row)];
        const toc_model::Node& n = m_model.nodes[static_cast<size_t>(r.node)];
        const widgets::Font f = RowFont(r.depth);
        dc.set_font(f);
        out += "row=" + std::to_string(row) + " depth=" + std::to_string(r.depth) +
               " font_px=" + std::to_string(f.px) +
               " weight=" + std::to_string(f.weight) +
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
    widgets::Canvas& dc = scratch_canvas();
    const int panelW = client_size().x;
    const int titleMaxX = std::max(PadX() + Em() * 3, panelW - RightPad());
    const int triW0 = std::max(8, static_cast<int>(std::lround(10 * DpiS())));
    int rows = 0, flat = 0, indented = 0, flatMax = 0, indentMax = 0;
    for (const toc_model::Row& r : m_rows) {
        const toc_model::Node& n = m_model.nodes[static_cast<size_t>(r.node)];
        dc.set_font(RowFont(r.depth));
        const int w = dc.measure_text(widgets::to_wide(n.label.c_str())).x;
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
    widgets::Canvas& dc = scratch_canvas();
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
    const widgets::Point cur(PadX() + 40, RowTopOf(row) + RowHeightAt(row) / 2);
    const widgets::Point cursor = to_screen(this, cur);
    const widgets::Rect tip = m_tip.ScreenRect();
    const bool inside = tip.width > 0 && tip.height > 0 && tip.contains(cursor);
    const int showsBefore = m_tipShows;
    const int hidesBefore = m_tipHides;
    OnLeaveWindow();
    const bool shownAfterLeave = m_tip.Visible();
    OnMotion(cur);
    const int hoverAfter = m_hover;
    OnHoverTimer();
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
        lastHit = RowAt(widgets::Point(client_size().x / 2, RowTopOf(lastRow) + lastH / 2));
        const toc_model::Row& r = m_rows[static_cast<std::size_t>(lastRow)];
        if (r.node >= 0 && r.node < static_cast<int>(m_model.nodes.size()))
            lastLabel = m_model.nodes[static_cast<std::size_t>(r.node)].label;
    }
    invalidate();
    std::string out = "first_screen_rows=" + std::to_string(vis) + " rows=" + std::to_string(n) +
                      " top=" + std::to_string(m_top) + " end=" + std::to_string(end) +
                      " last_row=" + std::to_string(lastRow) + " last_hit=" + std::to_string(lastHit) +
                      " last_visible=" + ((lastRow >= 0 && lastRow >= m_top && lastRow < end) ? "1" : "0") +
                      " last_row_h=" + std::to_string(lastH) + " last_label=" + lastLabel;
    return out;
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
                      std::to_string(client_size().y);
    const int end = VisibleEnd();
    int pass = 0;
    int fail = 0;
    for (int row = m_top; row < end; ++row) {
        const int h = RowHeightAt(row);
        const int hitMid = RowAt(widgets::Point(client_size().x / 2, RowTopOf(row) + h / 2));
        const bool hitTop = RowAt(widgets::Point(client_size().x / 2, RowTopOf(row))) == row;
        const bool hitBottom = RowAt(widgets::Point(client_size().x / 2, RowTopOf(row) + h - 1)) == row;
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
