// TocHoverTip.h —— 目录悬浮全名提示（单行，可横向延伸出目录栏）。
//
// 用户口径（2026-12-20）：「目录悬浮显示长标题，是横向扩展，不用怕超长度，就像正常的那样」。
// 因此这里不做多行浮层、不做栏内换行兜底：提示窗只有一行文字，宽度按完整标题实测，
// 可以盖到文档区上；右端越界屏幕时整体左移，保证读得全。
//
// 形态要求：看起来像「这一行变长了」，不是一个卡片——所以是无边框、无投影、
// 与面板同底色的纯色块，只有一条 1px 边线把它和底下的行分开。
// 不抢焦点：用 wxFrame(NO_TASKBAR|STAY_ON_TOP|BORDER_NONE) + ShowWithoutActivating()，
// 不用 wxPopupTransientWindow——后者在 MSW 上 Popup() 会抓鼠标捕获，把目录视图赖以
// 维持 hover 的 motion 事件吞掉（SIMP-23 也踩过「不会自动消失」的反向问题）。
#pragma once

#include <wx/wx.h>

class TocHoverTip {
public:
    TocHoverTip() = default;
    ~TocHoverTip();

    // anchor: 标题起点（屏幕坐标）；rowPx: 行高（提示窗高度与之相同，视觉上等同「行变长」）。
    void Show(wxWindow* owner, const wxString& text, const wxFont& font, const wxColour& bg,
              const wxColour& border, const wxColour& ink, const wxPoint& anchor, int bandPx,
              int minWidth);
    void Hide();
    bool Visible() const;
    wxRect ScreenRect() const;
    bool FrameShown() const;
    bool FrameExists() const { return m_frame != nullptr; }
    const wxString& Text() const { return m_text; }
    int TextWidth() const { return m_textW; }        // 墨迹宽（见 MeasureInkWidth）
    int TextAdvanceW() const { return m_textAdv; }   // 排版推进宽（GetTextExtent）
    bool Clipped() const { return m_clipped; }       // 一屏装不下 → 已截断并加省略号
    int FrameClientW() const { return m_frame ? m_frame->GetClientSize().x : 0; }
    int RequestedW() const { return m_reqW; }
    int PadPx() const;
    wxFont Font() const { return m_font; }

private:
    void Ensure(wxWindow* owner);
    // 墨迹宽：按排版推进宽先测一次，再把文字画到离屏位图上取最右墨迹列。
    // 全角标点（。，！）》…）的字身比推进会短半个字，用推进会留下「拖尾空白」，
    // 而这一行的口径是「文字结束后 8px 收口」，所以宽度必须按墨迹算。
    int MeasureInkWidth(const wxString& text, const wxFont& font, int* advOut);

    wxFrame* m_frame = nullptr;
    wxString m_text;
    wxFont m_font;
    wxColour m_bg, m_border, m_ink;
    int m_textW = 0;
    int m_textAdv = 0;
    int m_minW = 0;
    int m_reqW = 0;
    bool m_clipped = false;
    int m_h = 0;
    bool m_visible = false;
};
