// Draw.cpp —— 见 UiKit.height。
#include "Draw.h"
#include <SDL3/SDL.h>
#include "../Core/Theme.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cmath>

namespace draw {

widgets::Canvas& ScratchCanvas()
{
    struct Scratch {
        SDL_Surface* surface = SDL_CreateSurface(1, 1, SDL_PIXELFORMAT_RGBA32);
        widgets::Canvas* canvas = new widgets::Canvas(surface, 1.0);
        ~Scratch() { delete canvas; if (surface) SDL_DestroySurface(surface); }
    };
    static Scratch s;
    return *s.canvas;
}


widgets::Color Col(const ColorRGBA8& c)
{
    return widgets::rgb(c.r, c.g, c.b, c.a);
}

widgets::Color Mix(const ColorRGBA8& a, const ColorRGBA8& b, int pctB)
{
    const int p = std::clamp(pctB, 0, 100);
    auto mix = [p](int x, int y) { return static_cast<unsigned char>((x * (100 - p) + y * p) / 100); };
    return widgets::rgb(mix(a.r, b.r), mix(a.g, b.g), mix(a.b, b.b), mix(a.a, b.a));
}

widgets::Color OnAccent(const theme::ThemeTokens& t)
{
    return Col(t.window_bg);
}

widgets::Font FontPx(int px, bool bold)
{
    widgets::Font f;
    f.px = px > 0 ? px : 1;
    f.weight = bold ? 700 : 400;
    return f;
}

std::wstring U8(const std::string& s) { return widgets::to_wide(s); }

std::wstring Format(const wchar_t* fmt, ...)
{
    wchar_t buf[1024]{};
    va_list ap;
    va_start(ap, fmt);
    const int n = _vsnwprintf_s(buf, sizeof(buf) / sizeof(buf[0]), _TRUNCATE, fmt, ap);
    va_end(ap);
    if (n < 0) return std::wstring(fmt);
    return std::wstring(buf, static_cast<size_t>(n));
}
std::string ToU8(const std::wstring& s) { return widgets::to_utf8(s); }

// ---------------------------------------------------------------------------
// app.ico：读 ICO 目录里最大的一幅 32bpp DIB，转 SDL_Surface 后交给 SDL_SetWindowIcon。
// ---------------------------------------------------------------------------
namespace {

struct IconImage { int w = 0, h = 0; std::vector<unsigned char> rgba; };

bool load_ico_largest(const std::string& path, IconImage& out)
{
    SDL_IOStream* io = SDL_IOFromFile(path.c_str(), "rb");
    if (!io) return false;
    Sint64 size = SDL_GetIOSize(io);
    if (size <= 6) { SDL_CloseIO(io); return false; }
    std::vector<unsigned char> buf(static_cast<size_t>(size));
    const size_t got = SDL_ReadIO(io, buf.data(), buf.size());
    SDL_CloseIO(io);
    if (got != buf.size()) return false;

    auto rd16 = [&buf](size_t o) { return static_cast<int>(buf[o] | (buf[o + 1] << 8)); };
    auto rd32 = [&buf](size_t o) {
        return static_cast<unsigned>(buf[o]) | (static_cast<unsigned>(buf[o + 1]) << 8) |
               (static_cast<unsigned>(buf[o + 2]) << 16) | (static_cast<unsigned>(buf[o + 3]) << 24);
    };
    const int count = rd16(4);
    int best = -1, bestArea = 0;
    for (int i = 0; i < count; ++i) {
        const size_t e = 6 + static_cast<size_t>(i) * 16;
        if (e + 16 > buf.size()) break;
        const int w = buf[e] == 0 ? 256 : buf[e];
        const int h = buf[e + 1] == 0 ? 256 : buf[e + 1];
        if (w * h > bestArea) { bestArea = w * h; best = i; }
    }
    if (best < 0) return false;
    const size_t e = 6 + static_cast<size_t>(best) * 16;
    const size_t bytes = rd32(e + 8);
    const size_t off = rd32(e + 12);
    if (off + bytes > buf.size() || bytes < 40) return false;

    // BITMAPINFOHEADER
    const int bw = static_cast<int>(rd32(off + 4));
    const int bh = static_cast<int>(rd32(off + 8)) / 2;   // XOR + AND 两张，高度加倍
    const int bpp = rd16(off + 14);
    if (bw <= 0 || bh <= 0) return false;
    out.w = bw;
    out.h = bh;
    out.rgba.assign(static_cast<size_t>(bw) * static_cast<size_t>(bh) * 4, 0);

    if (bpp == 32) {
        const size_t px = off + 40;
        if (px + static_cast<size_t>(bw) * static_cast<size_t>(bh) * 4 > buf.size()) return false;
        for (int y = 0; y < bh; ++y) {   // DIB 自下而上
            for (int x = 0; x < bw; ++x) {
                const size_t si = px + (static_cast<size_t>(bh - 1 - y) * static_cast<size_t>(bw) +
                                        static_cast<size_t>(x)) * 4;
                const size_t di = (static_cast<size_t>(y) * static_cast<size_t>(bw) + static_cast<size_t>(x)) * 4;
                out.rgba[di + 0] = buf[si + 2];
                out.rgba[di + 1] = buf[si + 1];
                out.rgba[di + 2] = buf[si + 0];
                out.rgba[di + 3] = buf[si + 3];
            }
        }
        return true;
    }
    return false;
}

} // namespace

bool DumpWindowPng(widgets::Widget* w, const std::string& utf8_path)
{
    return widgets::dump_window_png(w, utf8_path);
}

void ApplyAppIcon(widgets::Widget* win)
{
    if (!win) return;
    SDL_Window* w = win->sdl_window();
    if (!w) return;
    const char* base = SDL_GetBasePath();
    if (!base) return;
    const std::string ico = std::string(base) + "app.ico";
    SDL_free(const_cast<char*>(base));
    IconImage img;
    if (!load_ico_largest(ico, img)) return;
    SDL_Surface* s = SDL_CreateSurfaceFrom(img.w, img.h, SDL_PIXELFORMAT_RGBA32,
                                           img.rgba.data(), img.w * 4);
    if (!s) return;
    SDL_SetWindowIcon(w, s);
    SDL_DestroySurface(s);
}

namespace {

template <typename Measure>
std::wstring EllipsizeBy(const std::wstring& s, int maxW, Measure measure)
{
    if (maxW <= 0) return std::wstring();
    if (measure(s).x <= maxW) return s;
    std::wstring out = s;
    const std::wstring ell(1, wchar_t(0x2026));
    while (out.size() > 1 && measure(out + ell).x > maxW) out.pop_back();
    return out + ell;
}

} // namespace

// ---------------------------------------------------------------------------
// Canvas（薄包装：全部落到 widgets::Canvas）
// ---------------------------------------------------------------------------

void Canvas::Rect(const widgets::Rect& r, const widgets::Color& fill)
{
    c_.set_brush(fill);
    c_.fill_rect(r);
}

void Canvas::Round(const widgets::Rect& r, double radius, const widgets::Color& fill)
{
    c_.set_brush(fill);
    c_.fill_round(r, radius);
}

void Canvas::RoundStroke(const widgets::Rect& r, double radius, const widgets::Color& col, double width)
{
    c_.set_pen(col, std::max(1, static_cast<int>(width)));
    c_.stroke_round(r, radius);
}

void Canvas::Line(int x1, int y1, int x2, int y2, const widgets::Color& col, double width)
{
    c_.set_pen(col, std::max(1, static_cast<int>(width)));
    c_.line(x1, y1, x2, y2);
}

void Canvas::Circle(int cx, int cy, int radius, const widgets::Color& fill)
{
    c_.set_brush(fill);
    c_.circle(cx, cy, radius);
}

void Canvas::CircleStroke(int cx, int cy, int radius, const widgets::Color& col, double width)
{
    c_.circle_stroke(cx, cy, radius, std::max(1, static_cast<int>(width)));
}

void Canvas::Checkmark(int x, int y, int w, int h, const widgets::Color& col, double stroke)
{
    const int sw = std::max(1, static_cast<int>(stroke));
    c_.set_pen(col, sw);
    c_.line(x + static_cast<int>(std::lround(w * 0.20)), y + static_cast<int>(std::lround(h * 0.54)),
            x + static_cast<int>(std::lround(w * 0.43)), y + static_cast<int>(std::lround(h * 0.76)));
    c_.line(x + static_cast<int>(std::lround(w * 0.43)), y + static_cast<int>(std::lround(h * 0.76)),
            x + static_cast<int>(std::lround(w * 0.82)), y + static_cast<int>(std::lround(h * 0.28)));
}

void Canvas::Chevron(int cx, int cy, int size, bool down, const widgets::Color& col, double stroke)
{
    const double h = size * 0.5;
    c_.set_pen(col, std::max(1, static_cast<int>(stroke)));
    if (down) {
        c_.line(static_cast<int>(std::lround(cx - h)), static_cast<int>(std::lround(cy - h * 0.35)),
                static_cast<int>(std::lround(cx)), static_cast<int>(std::lround(cy + h * 0.45)));
        c_.line(static_cast<int>(std::lround(cx)), static_cast<int>(std::lround(cy + h * 0.45)),
                static_cast<int>(std::lround(cx + h)), static_cast<int>(std::lround(cy - h * 0.35)));
    } else {
        c_.line(static_cast<int>(std::lround(cx - h * 0.45)), static_cast<int>(std::lround(cy - h)),
                static_cast<int>(std::lround(cx + h * 0.35)), static_cast<int>(std::lround(cy)));
        c_.line(static_cast<int>(std::lround(cx + h * 0.35)), static_cast<int>(std::lround(cy)),
                static_cast<int>(std::lround(cx - h * 0.45)), static_cast<int>(std::lround(cy + h)));
    }
}

void Canvas::Text(const std::wstring& s, int x, int y, const widgets::Font& f, const widgets::Color& col)
{
    c_.set_font(f);
    c_.set_text_color(col);
    c_.draw_text(s, x, y);
}

void Canvas::TextRot90(const std::wstring& s, int x, int y, const widgets::Font& f,
                       const widgets::Color& col)
{
    c_.set_font(f);
    c_.set_text_color(col);
    c_.draw_text_rot90(s, x, y);
}

widgets::Size Canvas::Measure(const std::wstring& s, const widgets::Font& f)
{
    c_.set_font(f);
    return c_.measure_text(s);
}

std::wstring Ellipsize(widgets::Canvas& cv, const std::wstring& s, int maxW)
{
    return EllipsizeBy(s, maxW, [&cv](const std::wstring& t) { return cv.measure_text(t); });
}

std::wstring Ellipsize(Canvas& cv, const std::wstring& s, const widgets::Font& f, int maxW)
{
    return EllipsizeBy(s, maxW, [&cv, &f](const std::wstring& t) { return cv.Measure(t, f); });
}

// ---------------------------------------------------------------------------
// 焦点环
// ---------------------------------------------------------------------------

namespace {

widgets::Rect focus_ring_rect(const widgets::Rect& base, const FocusRing& ring)
{
    return widgets::Rect(base.x - ring.insetLeft, base.y - ring.insetTop,
                         base.width + ring.insetLeft + ring.insetRight,
                         base.height + ring.insetTop + ring.insetBottom);
}

} // namespace

void DrawFocusRing(widgets::Canvas& c, const widgets::Rect& base, const FocusRing& ring)
{
    const widgets::Rect r = focus_ring_rect(base, ring);
    c.set_pen(ring.color, std::max(1, static_cast<int>(ring.width)));
    if (ring.radius > 0.0) c.stroke_round(r, ring.radius);
    else c.stroke_rect(r);
}

int DrawPreedit(widgets::Canvas& c, int x, int y, const std::wstring& preedit, const widgets::Font& f,
                const widgets::Color& text, const widgets::Color& underline)
{
    if (preedit.empty()) return 0;
    c.set_font(f);
    const widgets::Size m = c.measure_text(preedit);
    c.set_text_color(text);
    c.draw_text(preedit, x, y);
    const int uy = y + m.y - 1;
    c.set_pen(underline, 1);
    c.line(x, uy, x + m.x, uy);
    return m.x;
}

int PreeditCaretOffset(widgets::Canvas& c, const std::wstring& preedit, long preeditCaret,
                       const widgets::Font& f)
{
    const long n = static_cast<long>(preedit.size());
    const size_t cut = static_cast<size_t>(std::clamp<long>(preeditCaret, 0, n));
    if (cut == 0) return 0;
    c.set_font(f);
    return c.measure_text(preedit.substr(0, cut)).x;
}

// ---------------------------------------------------------------------------
// CaretBlink
// ---------------------------------------------------------------------------

namespace {
constexpr int kCaretBlinkMs = 530;   // 与系统光标默认闪烁周期一致
}

CaretBlink::CaretBlink(std::function<void()> on_toggle)
    : timer_(nullptr, 0), on_toggle_(std::move(on_toggle))
{
    timer_.on_tick = [this](int) { OnTick(); };
}

CaretBlink::~CaretBlink()
{
    timer_.stop();
}

void CaretBlink::SetActive(bool on)
{
    if (on == active_) return;
    active_ = on;
    visible_ = true;
    if (on) timer_.start(kCaretBlinkMs, true);
    else timer_.stop();
    if (on_toggle_) on_toggle_();
}

void CaretBlink::Kick()
{
    visible_ = true;
    if (active_) timer_.start(kCaretBlinkMs, true);
}

void CaretBlink::OnTick()
{
    if (!active_) return;
    visible_ = !visible_;
    timer_.start(kCaretBlinkMs, true);
    if (on_toggle_) on_toggle_();
}

// ---------------------------------------------------------------------------
// TextSink（编辑承接全部由 widgets::TextInput 承担）
// ---------------------------------------------------------------------------

void TextSink::Bind(widgets::Widget* parent)
{
    if (input_ || !parent) return;
    input_ = new widgets::TextInput(parent, widgets::Rect(0, 0, 1, 16));
    input_->show(false);
    input_->on_change = [this] {
        if (on_change) on_change();
    };
    input_->on_key = [this](const SDL_Event& e) { return on_key ? on_key(e) : false; };
}

void TextSink::ShowAt(const widgets::Rect& caret)
{
    if (!input_) return;
    input_->set_rect(widgets::Rect(caret.x, caret.y, std::max(1, caret.width), std::max(8, caret.height)));
    if (!input_->visible()) input_->show(true);
}

void TextSink::Focus()
{
    if (input_ && widgets::Widget::focus_widget() != input_) input_->set_focus();
}

void TextSink::Hide()
{
    if (input_ && input_->visible()) input_->show(false);
}

void TextSink::Style(const widgets::Color& bg, const widgets::Color& fg, const widgets::Font& f)
{
    (void)bg;
    (void)fg;
    (void)f;
    if (input_) input_->invalidate();
}

bool TextSink::IsFocused() const
{
    return input_ && widgets::Widget::focus_widget() == input_;
}

std::wstring TextSink::Value() const { return input_ ? input_->value() : std::wstring(); }

void TextSink::SetValue(const std::wstring& v)
{
    if (input_) input_->set_value(v);
}

long TextSink::InsertionPoint() const { return input_ ? input_->caret() : 0; }

bool TextSink::HasPreedit() const { return input_ && input_->has_preedit(); }

std::wstring TextSink::Preedit() const { return input_ ? input_->preedit() : std::wstring(); }

long TextSink::PreeditCaret() const { return input_ ? input_->preedit_caret() : 0; }

void TextSink::SetPreeditForTest(const std::wstring& s, long caret)
{
    if (input_) input_->set_preedit_for_test(s, caret);
}

long TextSink::SelFrom() const { return input_ ? input_->sel_from() : 0; }

long TextSink::SelTo() const { return input_ ? input_->sel_to() : 0; }

void TextSink::SetInsertion(long pos)
{
    if (input_) input_->set_insertion(pos);
}

void TextSink::SetSelection(long from, long to)
{
    if (input_) input_->set_selection(from, to);
}

void TextSink::SelectAll()
{
    if (input_) input_->select_all();
}

} // namespace draw
