// TocListView.h —— 目录栏自绘扁平分级列表（UI 重设计批 6）。
//
// 显示模式：不再用缩进表示层级。每行 = 层级编号（1 / 1.2 / 1.2.3，次要色）+ 标签
//（有子项的分组行加粗）+ 自绘折叠三角；左侧最多两级 1px 细轨提示归属（depth≥2
// 收敛为两级，避免深层缩进挤压标签）；选中行 = accent_soft 淡底 + 2px accent 脊；
// 悬停行 = hover_bg；仅分组行底部画 hairline。颜色全部取自 theme::current()，
// 主题切换后重绘即可；零平台特定 API（wxMSW / wxGTK3 同源）。
#pragma once

#include <wx/wx.h>
#include <wx/dcbuffer.h>

#include <functional>
#include <string>
#include <vector>

#include "../Core/Theme.h"
#include "TocModel.h"

class TocListView : public wxPanel {
public:
    // 宿主注入的回调（节点下标即稳定 id；-1 表示无命中）。
    std::function<void(int)> OnActivate;                                   // 单击/回车导航
    std::function<void(int, const wxPoint&)> OnContextMenu;                // 右键（屏幕坐标）
    std::function<void(const std::string&, const wxPoint&)> OnHover;       // 悬停（标签, 屏幕坐标）
    std::function<void()> OnLeave;
    // 右列文本（页码 / 全书百分比 / 空）。宿主按书的类型注入：页族书给页码，
    // reflowable 书给「条目起点的全书百分比」。未注入时回落到 page_label（spine+1）。
    std::function<std::string(int)> RowPageText;

    explicit TocListView(wxWindow* parent);

    void SetModel(toc_model::Model model);
    const toc_model::Model& GetModel() const { return m_model; }
    void Relayout();                       // 模型/展开态变更后重算可见行

    int SelectedNode() const { return m_sel; }
    void SetSelectedNode(int node, bool ensureVisible);
    void ClearSelection();
    void EnsureVisible(int node);          // 不可见时自动展开祖先链

    void ExpandAll();
    void CollapseAll();
    void ToggleNode(int node);

    int NodeAt(const wxPoint& p) const;    // 命中测试（钩子/右键共用）
    int RowCount() const { return static_cast<int>(m_rows.size()); }
    void ApplyTheme() { Refresh(false); }

private:
    // 全书一条轴：编号右边缘对齐到 number_end，标题从 title_x 起排（与层级无关）。
    // 按完整模型（不只是可见行）预算，展开/折叠/滚动都不会让轴跳动。
    struct ColumnAxis {
        int column_width = 0;
        int number_end = 0;
        int title_x = 0;
    };

    template <typename C>
    static wxColour col(const C& c) { return wxColour(c.r, c.g, c.b, c.a); }

    double DpiS() const { const wxSize d = GetDPI(); return d.y > 0 ? d.y / 96.0 : 1.0; }
    int RowH() const { return std::max(26, static_cast<int>(29 * DpiS())); }
    int Em() const;                                        // 正文字号（DIP）
    int TitleGap() const { return Em() / 2; }              // 编号列→标题 0.5em
    void RebuildAxis(wxDC& dc);
    ColumnAxis Axis() const { return m_axis; }
    int VisRows() const { return std::max(1, GetClientSize().GetHeight() / RowH()); }
    int BarW() const { return std::max(4, static_cast<int>(6 * DpiS())); }
    bool BarShown() const { return static_cast<int>(m_rows.size()) > VisRows(); }
    int MaxTop() const { return std::max(0, static_cast<int>(m_rows.size()) - VisRows()); }
    int ContentW() const;
    int RowAt(const wxPoint& p) const;
    wxRect BarRect() const;
    wxRect ThumbRect() const;
    int TriZoneW() const { return static_cast<int>(14 * DpiS()); }
    int PadX() const { return static_cast<int>(10 * DpiS()); }
    int RightPad() const { return static_cast<int>(24 * DpiS()); }        // 含滚动条留白
    int PageGap() const { return std::max(6, static_cast<int>(10 * DpiS())); }  // 标题↔页码

    // 被省略号截断的行在悬浮/键盘选中后于原位置展开全名（浮层覆盖邻行，不重排布局）。
    void OnHoverTimer(wxTimerEvent&);
    void SetExpandedRow(int row);
    void DrawExpandedOverlay(wxDC& dc);
    std::vector<wxString> WrapLabel(wxDC& dc, const wxString& text, int maxW, int maxLines) const;

    void OnPaint(wxPaintEvent&);
    void OnDown(wxMouseEvent& e);
    void OnUp(wxMouseEvent& e);
    void OnDClick(wxMouseEvent& e);
    void OnMotion(wxMouseEvent& e);
    void OnLeaveWindow(wxMouseEvent&);
    void OnWheel(wxMouseEvent& e);
    void OnKey(wxKeyEvent& e);
    void OnContext(wxContextMenuEvent& e);
    void OnSize(wxSizeEvent& e);
    void ScrollTo(int top);
    void MoveSelection(int delta, bool activate);

    toc_model::Model m_model;
    std::vector<toc_model::Row> m_rows;
    ColumnAxis m_axis;
    std::vector<int> m_numberForm;     // 下标 = 节点：该编号实际采用的段数形式
    bool m_axisStale = true;
    std::vector<bool> m_truncated;     // 下标 = 可见行号：标签是否被省略号截断
    wxTimer m_hoverTimer;              // 悬浮展开延迟
    int m_expandRow = -1;              // 当前展开全名的可见行号（-1 = 无）
    int m_sel = -1;
    int m_hover = -1;
    int m_top = 0;
    bool m_dragBar = false;
    int m_dragOffset = 0;
};
