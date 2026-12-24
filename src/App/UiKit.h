// UiKit.h —— 自绘界面共用绘图与输入承接工具（零 HTML、零平台特定 API）。
//
// 设计口径（2026-12 设置/字体/查找界面重设计）：
//   1. 所有界面由 wxDC + 主题 token 直接绘制，双缓冲避免闪烁；
//   2. 文本输入不自绘键盘处理，而是叠放 1px 宽的原生 wxTextCtrl 承接
//      IME/选区/剪贴板（通用 wxWindow 收不到 IME 提交），显示仍由自绘完成；
//   3. 颜色/圆角/字号统一由本模块提供，保证各界面观感一致。
#pragma once

#include <wx/wx.h>
#include <wx/textctrl.h>
#include <wx/timer.h>

#include <functional>
#include <string>
#include <vector>

#include "../Core/ColorTypes.h"

namespace theme { struct ThemeTokens; }

namespace uikit {

wxColour Col(const ColorRGBA8& c);
// accent 底上的文字色：design-spec §1「反色文字取 bg」＝窗口底色；与 HTML 侧
// （.sr-btn-primary / hero-cta 用 color: var(--sr-bg)）同一口径，三套主题 + 高对比
// 主题下对 accent 的对比度都 ≥ 4.8（旧亮度判据在 Ink 1.90 / Contrast 1.55 不达标）。
wxColour OnAccent(const theme::ThemeTokens& t);
// pctB: 0..100，b 的混合占比。
wxColour Mix(const ColorRGBA8& a, const ColorRGBA8& b, int pctB);

// 像素字号：设计刻度一律以 DIP(px) 表达（见 DesignMetrics.h），绕开 pt 换算的余数。
wxFont FontPx(int px, bool bold = false);
wxString U8(const std::string& s);
std::string ToU8(const wxString& s);
wxString Ellipsize(wxDC& dc, const wxString& s, int maxW);

// 所有顶层窗口统一使用部署目录的 app.ico（含多尺寸）。
void ApplyAppIcon(wxTopLevelWindow* win);

// 抗锯齿形状 + 清晰文字（形状走 wxGraphicsContext，文字走 DC/ClearType）。
class Canvas {
public:
    explicit Canvas(wxDC& dc);
    ~Canvas();
    Canvas(const Canvas&) = delete;
    Canvas& operator=(const Canvas&) = delete;

    void Rect(const wxRect& r, const wxColour& fill);
    void Round(const wxRect& r, double radius, const wxColour& fill);
    void RoundStroke(const wxRect& r, double radius, const wxColour& c, double width = 1.0);
    void Line(int x1, int y1, int x2, int y2, const wxColour& c, double width = 1.0);
    void Circle(int cx, int cy, int radius, const wxColour& fill);
    void CircleStroke(int cx, int cy, int radius, const wxColour& c, double width);
    void Checkmark(int x, int y, int w, int h, const wxColour& c, double stroke);
    void Chevron(int cx, int cy, int size, bool down, const wxColour& c, double stroke);
    void Text(const wxString& s, int x, int y, const wxFont& f, const wxColour& c);
    // 侧排文字：整串顺时针转 90°，沿 +y（向下）推进。字形由 GC 的旋转矩阵按物理分辨率
    // 重新栅格化，不是把横排位图重采样。`x` 是行内起点的右缘，`y` 是文字块顶端。
    void TextRot90(const wxString& s, int x, int y, const wxFont& f, const wxColour& c);
    wxSize Measure(const wxString& s, const wxFont& f);
    wxDC& dc() { return dc_; }

private:
    void FlushGc();
    wxGraphicsContext* Gc();

    wxDC& dc_;
    wxGraphicsContext* gc_ = nullptr;
};

// 按指定字体测量并尾部省略（Canvas 文字绘制前调用，避免依赖 DC 残留字体）。
wxString Ellipsize(Canvas& cv, const wxString& s, const wxFont& f, int maxW);

// ---- 焦点环（C26：全仓唯一实现）----
// 四处调用点的差异全部落成参数：颜色（统一 focus_ring）/ 线宽 / 四边外扩量 / 圆角 / 点线。
// inset*：正 = 向矩形外扩，负 = 向内缩（像素）。wxDC 版不做抗锯齿（目录、顶栏原口径），
// Canvas 版走 wxGraphicsContext（设置、统计原口径）——两个重载是同一份几何与参数契约。
struct FocusRing {
    wxColour color;
    double width = 1.0;
    int insetLeft = 0, insetTop = 0, insetRight = 0, insetBottom = 0;
    double radius = 0.0;
    bool dotted = false;   // 仅 wxDC 版有效（Canvas 无虚线笔）
};
void DrawFocusRing(wxDC& dc, const wxRect& base, const FocusRing& ring);
void DrawFocusRing(Canvas& cv, const wxRect& base, const FocusRing& ring);

// 自绘输入框里的输入法组字串：文字 + 下划线（与已提交文本区分），从 x 起画。
// 返回占用宽度，调用方据此把插入符画在组字光标之后。
int DrawPreedit(Canvas& cv, int x, int y, const wxString& preedit, const wxFont& f,
                const wxColour& text, const wxColour& underline);
// 组字光标相对组字串起点的水平偏移（像素）。
int PreeditCaretOffset(Canvas& cv, const wxString& preedit, long preeditCaret, const wxFont& f);

// 自绘输入光标闪烁器：系统 caret 画在 1px 承接器里，高 DPI 下被裁、深色主题
// 下与底色同色，均不可见。自绘输入框统一由它驱动一条竖线的显隐。
class CaretBlink {
public:
    explicit CaretBlink(std::function<void()> on_toggle);
    ~CaretBlink();
    CaretBlink(const CaretBlink&) = delete;
    CaretBlink& operator=(const CaretBlink&) = delete;

    void SetActive(bool on);   // 聚焦开始编辑 / 失焦停止（true 时重置为可见）
    void Kick();               // 输入/点击等活动：重置为可见并重新计时
    bool Visible() const { return visible_; }

private:
    void OnTick(wxTimerEvent&);

    wxEvtHandler handler_;
    wxTimer timer_;
    std::function<void()> on_toggle_;
    bool active_ = false;
    bool visible_ = true;
};

// 1px 宽原生编辑承接器：显示由调用方自绘，本类只接键盘/IME/选区。
class TextSink {
public:
    ~TextSink();

    std::function<void()> on_change;           // 文本或选区变化
    std::function<bool(wxKeyEvent&)> on_key;   // 返回 true 表示已处理

    void Bind(wxWindow* parent);               // 惰性创建（首用前调用一次）
    void ShowAt(const wxRect& caret);          // 置于 1px 光标列（父坐标）
    void Hide();
    void Focus();
    void Style(const wxColour& bg, const wxColour& fg, const wxFont& f);

    bool IsFocused() const;
    bool Owns(const wxWindow* w) const { return w == ctrl_; }
    wxTextCtrl* ctrl() const { return ctrl_; }

    wxString Value() const;
    void SetValue(const wxString& v);          // 不触发 on_change
    long InsertionPoint() const;
    // 输入法组字串（尚未提交）：空表示没有正在组字。宿主自绘时用 DrawPreedit 画。
    bool HasPreedit() const;
    wxString Preedit() const;
    long PreeditCaret() const;
    long SelFrom() const;
    long SelTo() const;
    void SetInsertion(long pos);
    void SetSelection(long from, long to);
    void SelectAll();

private:
    wxTextCtrl* ctrl_ = nullptr;
    bool guard_ = false;
};

} // namespace uikit
