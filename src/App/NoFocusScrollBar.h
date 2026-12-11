#pragma once

// 不参与键盘/焦点导航的滚动条。
// 原生 wxScrollBar 会抢走 wx 焦点，导致宿主（画布 / HtmlPanel / 查找结果列表）
// 收不到按键——表现为点击滚动条后键盘整体失效，直到再次点击宿主。
#include <wx/scrolbar.h>

class NoFocusScrollBar : public wxScrollBar
{
public:
    NoFocusScrollBar(wxWindow* parent, wxWindowID id, const wxPoint& pos,
                     const wxSize& size, long style)
        : wxScrollBar(parent, id, pos, size, style) {}
    bool AcceptsFocus() const override { return false; }
    bool AcceptsFocusFromKeyboard() const override { return false; }
};
