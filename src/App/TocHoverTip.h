// TocHoverTip.height —— 目录悬浮全名提示（单行，可横向延伸出目录栏）。
//
// 用户口径（2026-12-20）：「目录悬浮显示长标题，是横向扩展，不用怕超长度，就像正常的那样」。
// 因此这里不做多行浮层、不做栏内换行兜底：提示窗只有一行文字，宽度按完整标题实测，
// 可以盖到文档区上；右端越界屏幕时整体左移，保证读得全。
//
// 形态要求：看起来像「这一行变长了」，不是一个卡片——所以是无边框、无投影、
// 与面板同底色的纯色块，只有一条 1px 边线把它和底下的行分开。
// 不抢焦点：独立顶层窗口（SDL_WINDOW_BORDERLESS | SDL_WINDOW_TOOLTIP），显示时不激活。
#pragma once

#include "../Widgets/Widgets.h"

#include <functional>
#include <string>

class TocHoverTip {
public:
    class TipWindow : public widgets::Widget {
    public:
        TipWindow();
        void on_paint(widgets::Canvas& c) override;
        bool on_event(const SDL_Event& e) override;

        std::function<void()> on_leave;
        std::function<void()> on_dismiss;
        std::wstring text;
        widgets::Font font;
        widgets::Color bg{}, border{}, ink{};
    };

    TocHoverTip() = default;
    ~TocHoverTip();

    // anchor: 标题起点（屏幕坐标）；bandPx: 行高（提示窗高度与之相同，视觉上等同「行变长」）。
    void Show(widgets::Widget* owner, const std::wstring& text, const widgets::Font& font,
              const widgets::Color& bg, const widgets::Color& border, const widgets::Color& ink,
              const widgets::Point& anchor, int bandPx, int minWidth);
    void Hide();
    void SetCallbacks(std::function<void()> onLeave, std::function<void()> onDismiss);
    bool Visible() const;
    widgets::Rect ScreenRect() const;
    bool FrameShown() const;
    bool FrameExists() const { return m_win != nullptr; }
    const std::wstring& Text() const { return m_text; }
    int TextWidth() const { return m_textW; }        // 墨迹宽（见 MeasureInkWidth）
    int TextAdvanceW() const { return m_textAdv; }   // 排版推进宽
    bool Clipped() const { return m_clipped; }       // 一屏装不下 → 已截断并加省略号
    int FrameClientW() const { return m_win ? m_win->client_size().x : 0; }
    int RequestedW() const { return m_reqW; }
    int PadPx() const;
    widgets::Font Font() const { return m_font; }

private:
    void Ensure(widgets::Widget* owner);
    // 墨迹宽：按排版推进宽先测一次，再把文字画到离屏画布上取最右墨迹列。
    // 全角标点（。，！）》…）的字身比推进会短半个字，用推进会留下「拖尾空白」，
    // 而这一行的口径是「文字结束后 8px 收口」，所以宽度必须按墨迹算。
    int MeasureInkWidth(const std::wstring& text, const widgets::Font& font, int* advOut);

    TipWindow* m_win = nullptr;
    std::function<void()> m_onLeave;
    std::function<void()> m_onDismiss;
    std::wstring m_text;
    widgets::Font m_font;
    widgets::Color m_bg{}, m_border{}, m_ink{};
    int m_textW = 0;
    int m_textAdv = 0;
    int m_minW = 0;
    int m_reqW = 0;
    bool m_clipped = false;
    int m_h = 0;
    bool m_visible = false;
};
