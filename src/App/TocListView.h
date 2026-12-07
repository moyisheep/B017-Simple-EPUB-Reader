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
    template <typename C>
    static wxColour col(const C& c) { return wxColour(c.r, c.g, c.b, c.a); }

    double DpiS() const { const wxSize d = GetDPI(); return d.y > 0 ? d.y / 96.0 : 1.0; }
    int RowH() const { return std::max(28, static_cast<int>(30 * DpiS())); }
    int VisRows() const { return std::max(1, GetClientSize().GetHeight() / RowH()); }
    int BarW() const { return std::max(4, static_cast<int>(6 * DpiS())); }
    bool BarShown() const { return static_cast<int>(m_rows.size()) > VisRows(); }
    int MaxTop() const { return std::max(0, static_cast<int>(m_rows.size()) - VisRows()); }
    int ContentW() const;
    int RowAt(const wxPoint& p) const;
    wxRect BarRect() const;
    wxRect ThumbRect() const;
    int TriZoneW() const { return static_cast<int>(14 * DpiS()); }
    int RailGap() const { return static_cast<int>(10 * DpiS()); }
    int PadX() const { return static_cast<int>(10 * DpiS()); }

    void OnPaint(wxPaintEvent&);
    void OnDown(wxMouseEvent& e);
    void OnUp(wxMouseEvent& e);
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
    int m_sel = -1;
    int m_hover = -1;
    int m_top = 0;
    bool m_dragBar = false;
    int m_dragOffset = 0;
};
