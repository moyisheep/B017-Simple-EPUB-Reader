// Draw.height —— 自绘界面共用绘图与输入承接工具（零 HTML、零平台特定 API）。
//
// 设计口径（2026-12 设置/字体/查找界面重设计）：
//   1. 所有界面由 widgets::Canvas + 主题 token 直接绘制；
//   2. 文本输入不自绘键盘处理，而是由 widgets::TextInput 承接
//      IME/选区/剪贴板，显示仍由自绘完成；
//   3. 颜色/圆角/字号统一由本模块提供，保证各界面观感一致。
#pragma once

#include "../Widgets/Widgets.h"
#include "../Widgets/TextInput.h"

#include <functional>
#include <string>
#include <vector>

#include "../Core/ColorTypes.h"

namespace theme { struct ThemeTokens; }

namespace draw {

widgets::Color Col(const ColorRGBA8& c);
// accent 底上的文字色：design-spec §1「反色文字取 bg」＝窗口底色；与 HTML 侧
// （.sr-btn-primary / hero-cta 用 color: var(--sr-bg)）同一口径，三套主题 + 高对比
// 主题下对 accent 的对比度都 ≥ 4.8（旧亮度判据在 Ink 1.90 / Contrast 1.55 不达标）。
widgets::Color OnAccent(const theme::ThemeTokens& t);
// pctB: 0..100，b 的混合占比。
widgets::Color Mix(const ColorRGBA8& a, const ColorRGBA8& b, int pctB);

// 像素字号：设计刻度一律以 DIP(px) 表达（见 DesignMetrics.height），绕开 pt 换算的余数。
// 字重 1..1000：bold → 700，常规 400；550 为中间档（半粗标题）。
widgets::Font FontPx(int px, bool bold = false);
std::wstring U8(const std::string& s);
// 宽字符 printf 风格格式化（原 wxString::Format）。
std::wstring Format(const wchar_t* fmt, ...);
std::string ToU8(const std::wstring& s);
std::wstring Ellipsize(widgets::Canvas& cv, const std::wstring& s, int maxW);

// 一次性离屏草稿画布（量文本 / 预先算布局用；1x1 表面，不落屏）。
// 目录栏与标签条的预排版共用同一份，别再各建一个 static 表面。
widgets::Canvas& ScratchCanvas();

// 把控件所在顶层窗口的当前表面存成 PNG（取证钩子）。
bool DumpWindowPng(widgets::Widget* w, const std::string& utf8_path);

// 所有顶层窗口统一使用部署目录的 app.ico（含多尺寸）。
void ApplyAppIcon(widgets::Widget* win);

// 抗锯齿形状 + 清晰文字：全部落到 widgets::Canvas（软件光栅 + FreeType）。
class Canvas {
public:
    explicit Canvas(widgets::Canvas& c) : c_(c) {}

    void Rect(const widgets::Rect& r, const widgets::Color& fill);
    void Round(const widgets::Rect& r, double radius, const widgets::Color& fill);
    void RoundStroke(const widgets::Rect& r, double radius, const widgets::Color& col, double width = 1.0);
    void Line(int x1, int y1, int x2, int y2, const widgets::Color& col, double width = 1.0);
    void Circle(int cx, int cy, int radius, const widgets::Color& fill);
    void CircleStroke(int cx, int cy, int radius, const widgets::Color& col, double width);
    void Checkmark(int x, int y, int w, int h, const widgets::Color& col, double stroke);
    void Chevron(int cx, int cy, int size, bool down, const widgets::Color& col, double stroke);
    void Text(const std::wstring& s, int x, int y, const widgets::Font& f, const widgets::Color& col);
    // 侧排文字：整串顺时针转 90°，沿 +y（向下）推进。
    void TextRot90(const std::wstring& s, int x, int y, const widgets::Font& f, const widgets::Color& col);
    widgets::Size Measure(const std::wstring& s, const widgets::Font& f);
    widgets::Canvas& canvas() { return c_; }

private:
    widgets::Canvas& c_;
};

// 按指定字体测量并尾部省略（Canvas 文字绘制前调用）。
std::wstring Ellipsize(Canvas& cv, const std::wstring& s, const widgets::Font& f, int maxW);

// ---- 焦点环（C26：全仓唯一实现）----
struct FocusRing {
    widgets::Color color{};
    double width = 1.0;
    int insetLeft = 0, insetTop = 0, insetRight = 0, insetBottom = 0;
    double radius = 0.0;
    bool dotted = false;
};
void DrawFocusRing(widgets::Canvas& c, const widgets::Rect& base, const FocusRing& ring);

// 自绘输入框里的输入法组字串：文字 + 下划线（与已提交文本区分），从 x 起画。
// 返回占用宽度，调用方据此把插入符画在组字光标之后。
int DrawPreedit(widgets::Canvas& c, int x, int y, const std::wstring& preedit, const widgets::Font& f,
                const widgets::Color& text, const widgets::Color& underline);
// 组字光标相对组字串起点的水平偏移（像素）。
int PreeditCaretOffset(widgets::Canvas& c, const std::wstring& preedit, long preeditCaret,
                       const widgets::Font& f);

// 自绘输入光标闪烁器：由 SDL 定时器驱动一条竖线的显隐。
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
    void OnTick();

    widgets::Timer timer_;
    std::function<void()> on_toggle_;
    bool active_ = false;
    bool visible_ = true;
};

// 自绘输入框的编辑承接器：键盘/IME/选区/剪贴板由 widgets::TextInput 承接。
class TextSink {
public:
    std::function<void()> on_change;                          // 文本或选区变化
    std::function<bool(const SDL_Event&)> on_key;             // 返回 true 表示已处理

    void Bind(widgets::Widget* parent);                        // 惰性创建（首用前调用一次）
    void ShowAt(const widgets::Rect& caret);                   // 置于 1px 光标列（父坐标）
    void Hide();
    void Focus();
    void Style(const widgets::Color& bg, const widgets::Color& fg, const widgets::Font& f);

    bool IsFocused() const;
    bool Owns(const widgets::Widget* w) const { return w == input_; }

    std::wstring Value() const;
    void SetValue(const std::wstring& v);                      // 不触发 on_change
    long InsertionPoint() const;
    bool HasPreedit() const;
    std::wstring Preedit() const;
    long PreeditCaret() const;
    void SetPreeditForTest(const std::wstring& s, long caret);
    long SelFrom() const;
    long SelTo() const;
    void SetInsertion(long pos);
    void SetSelection(long from, long to);
    void SelectAll();

private:
    widgets::TextInput* input_ = nullptr;
};

} // namespace draw
