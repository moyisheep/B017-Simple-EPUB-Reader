// UiKit.cpp —— 见 UiKit.h。
#include "UiKit.h"

#include <wx/graphics.h>
#include <wx/dcclient.h>
#include <wx/dcmemory.h>
#include <wx/dcprint.h>
#include <wx/filename.h>
#include <wx/iconbndl.h>
#include <wx/settings.h>
#include <wx/stdpaths.h>

#include <algorithm>

namespace uikit {

wxColour Col(const ColorRGBA8& c)
{
    return wxColour(c.r, c.g, c.b, c.a);
}

wxColour Mix(const ColorRGBA8& a, const ColorRGBA8& b, int pctB)
{
    const int p = std::clamp(pctB, 0, 100);
    auto mix = [p](int x, int y) { return static_cast<unsigned char>((x * (100 - p) + y * p) / 100); };
    return wxColour(mix(a.r, b.r), mix(a.g, b.g), mix(a.b, b.b),
                    mix(a.a, b.a));
}

wxFont Font(double pt, bool bold)
{
    // 以平台系统 UI 字体（Segoe UI / .AppleSystemUIFont / 桌面默认）为底，
    // 只调整字号字重：不写死族名，各平台都拿到本机最合适的界面字形。
    wxFont f = wxSystemSettings::GetFont(wxSYS_DEFAULT_GUI_FONT);
    f.SetFractionalPointSize(pt);
    if (bold) f.MakeBold();
    else if (f.GetWeight() != wxFONTWEIGHT_NORMAL) f.SetWeight(wxFONTWEIGHT_NORMAL);
    return f;
}

wxFont FontPx(int px, bool bold)
{
    wxFont f = wxSystemSettings::GetFont(wxSYS_DEFAULT_GUI_FONT);
    f.SetPixelSize(wxSize(0, px > 0 ? px : 1));
    if (bold) f.MakeBold();
    else if (f.GetWeight() != wxFONTWEIGHT_NORMAL) f.SetWeight(wxFONTWEIGHT_NORMAL);
    return f;
}

wxFont FontPxExact(double px, bool bold)
{
    wxFont f = wxSystemSettings::GetFont(wxSYS_DEFAULT_GUI_FONT);
    // 96dpi 下 1px = 0.75pt；与 pt×96/72 互为逆运算，逐位还原旧字号。
    f.SetFractionalPointSize(px * 72.0 / 96.0);
    if (bold) f.MakeBold();
    else if (f.GetWeight() != wxFONTWEIGHT_NORMAL) f.SetWeight(wxFONTWEIGHT_NORMAL);
    return f;
}

wxString U8(const std::string& s)
{
    return wxString::FromUTF8(s.c_str());
}

std::string ToU8(const wxString& s)
{
    return std::string(s.utf8_str());
}

void ApplyAppIcon(wxTopLevelWindow* win)
{
    if (!win) return;
    const wxString exe = wxStandardPaths::Get().GetExecutablePath();
    if (exe.empty()) return;
    const wxString ico = wxFileName(exe).GetPath() + wxFILE_SEP_PATH + wxT("app.ico");
    if (!wxFileName::FileExists(ico)) return;
    wxIconBundle bundle;
    bundle.AddIcon(ico, wxBITMAP_TYPE_ICO);
    if (bundle.GetIconCount() == 0) {
        wxIcon icon(ico, wxBITMAP_TYPE_ICO);
        if (icon.IsOk()) bundle.AddIcon(icon);
    }
    if (bundle.GetIconCount() > 0) win->SetIcons(bundle);
}

wxString Ellipsize(wxDC& dc, const wxString& s, int maxW)
{
    if (maxW <= 0) return wxEmptyString;
    // 省略号必须是 U+2026 的 UTF-8 三字节（0xE2 0x80 0xA6）。本仓 wxT(x) 是 L##x
    // （src/Platform/SdlCompat/wx/sr_base.h:30），若用 wxT 包住这三个字节常量，
    // 会得到宽字符 U+00E2/U+0080/U+00A6，屏幕上就是「â」+ 控制符 —— 表头「PRINCIPLES Oâ」的成因。
    if (dc.GetTextExtent(s).x <= maxW) return s;
    wxString out = s;
    while (out.length() > 1 &&
           dc.GetTextExtent(out + wxString::FromUTF8("\xE2\x80\xA6")).x > maxW)
        out.RemoveLast();
    return out + wxString::FromUTF8("\xE2\x80\xA6");
}

// ---------------------------------------------------------------------------
// Canvas
// ---------------------------------------------------------------------------

Canvas::Canvas(wxDC& dc) : dc_(dc) {}

Canvas::~Canvas()
{
    if (gc_) {
        gc_->Flush();
        delete gc_;
    }
}

void Canvas::TextRot90(const wxString& s, int x, int y, const wxFont& f, const wxColour& c)
{
    // 底层将字形按物理分辨率栅格化后整体顺时针转 90°（像素重排，不重采样），
    // 所以字形仍是清晰的，而不是把横排位图拉伸成竖条。(x,y) = 文字块左上角。
    dc_.SetFont(f);
    dc_.SetTextForeground(c);
    dc_.DrawTextRot90(s, x, y);
}
void Canvas::FlushGc()
{
    if (gc_) gc_->Flush();
}

wxGraphicsContext* Canvas::Gc()
{
    if (gc_) return gc_;
    // wxGraphicsContext::Create 只接受具体 DC 类型；按实际类型分派，
    // wxAutoBufferedPaintDC 归入 wxMemoryDC 分支。
    if (auto* m = dynamic_cast<wxMemoryDC*>(&dc_))
        gc_ = wxGraphicsContext::Create(*m);
    else if (auto* w = dynamic_cast<wxWindowDC*>(&dc_))
        gc_ = wxGraphicsContext::Create(*w);
    else if (auto* p = dynamic_cast<wxPrinterDC*>(&dc_))
        gc_ = wxGraphicsContext::Create(*p);
    return gc_;
}

void Canvas::Rect(const wxRect& r, const wxColour& fill)
{
    FlushGc();
    dc_.SetPen(*wxTRANSPARENT_PEN);
    dc_.SetBrush(wxBrush(fill));
    dc_.DrawRectangle(r);
}

void Canvas::Round(const wxRect& r, double radius, const wxColour& fill)
{
    if (!Gc()) {}
    if (!gc_) { Rect(r, fill); return; }
    gc_->SetPen(*wxTRANSPARENT_PEN);
    gc_->SetBrush(wxBrush(fill));
    gc_->DrawRoundedRectangle(r.x, r.y, r.width, r.height, radius);
}

void Canvas::RoundStroke(const wxRect& r, double radius, const wxColour& c, double width)
{
    if (!Gc()) {}
    if (!gc_) {
        FlushGc();
        dc_.SetPen(wxPen(c, static_cast<int>(width)));
        dc_.SetBrush(*wxTRANSPARENT_BRUSH);
        dc_.DrawRectangle(r);
        return;
    }
    gc_->SetPen(wxPen(c, static_cast<int>(width)));
    gc_->SetBrush(*wxTRANSPARENT_BRUSH);
    // 描边内缩半个线宽，避免右/下缘被裁。
    const double inset = width * 0.5;
    gc_->DrawRoundedRectangle(r.x + inset, r.y + inset,
                              std::max(0.0, r.width - width),
                              std::max(0.0, r.height - width), radius);
}

namespace {

wxRect focus_ring_rect(const wxRect& base, const uikit::FocusRing& ring)
{
    return wxRect(base.x - ring.insetLeft, base.y - ring.insetTop,
                  base.width + ring.insetLeft + ring.insetRight,
                  base.height + ring.insetTop + ring.insetBottom);
}

} // namespace

void DrawFocusRing(wxDC& dc, const wxRect& base, const FocusRing& ring)
{
    const wxRect r = focus_ring_rect(base, ring);
    dc.SetBrush(*wxTRANSPARENT_BRUSH);
    dc.SetPen(wxPen(ring.color, std::max(1, static_cast<int>(ring.width)),
                    ring.dotted ? wxPENSTYLE_DOT : wxPENSTYLE_SOLID));
    if (ring.radius > 0.0) dc.DrawRoundedRectangle(r, static_cast<int>(ring.radius));
    else dc.DrawRectangle(r);
}

void DrawFocusRing(Canvas& cv, const wxRect& base, const FocusRing& ring)
{
    cv.RoundStroke(focus_ring_rect(base, ring), ring.radius, ring.color, ring.width);
}

void Canvas::Line(int x1, int y1, int x2, int y2, const wxColour& c, double width)
{
    FlushGc();
    dc_.SetPen(wxPen(c, std::max(1, static_cast<int>(width))));
    dc_.DrawLine(x1, y1, x2, y2);
}

void Canvas::Circle(int cx, int cy, int radius, const wxColour& fill)
{
    if (!Gc()) {}
    if (!gc_) return;
    gc_->SetPen(*wxTRANSPARENT_PEN);
    gc_->SetBrush(wxBrush(fill));
    gc_->DrawEllipse(cx - radius, cy - radius, radius * 2.0, radius * 2.0);
}

void Canvas::CircleStroke(int cx, int cy, int radius, const wxColour& c, double width)
{
    if (!Gc()) {}
    if (!gc_) return;
    gc_->SetPen(wxPen(c, static_cast<int>(width)));
    gc_->SetBrush(*wxTRANSPARENT_BRUSH);
    gc_->DrawEllipse(cx - radius, cy - radius, radius * 2.0, radius * 2.0);
}

void Canvas::Checkmark(int x, int y, int w, int h, const wxColour& c, double stroke)
{
    if (!Gc()) {}
    if (!gc_) return;
    gc_->SetPen(wxPen(c, static_cast<int>(std::max(1.0, stroke))));
    gc_->SetBrush(*wxTRANSPARENT_BRUSH);
    wxGraphicsPath path = gc_->CreatePath();
    path.MoveToPoint(x + w * 0.20, y + h * 0.54);
    path.AddLineToPoint(x + w * 0.43, y + h * 0.76);
    path.AddLineToPoint(x + w * 0.82, y + h * 0.28);
    gc_->StrokePath(path);
}

void Canvas::Chevron(int cx, int cy, int size, bool down, const wxColour& c, double stroke)
{
    if (!Gc()) {}
    if (!gc_) return;
    const double h = size * 0.5;
    gc_->SetPen(wxPen(c, static_cast<int>(std::max(1.0, stroke))));
    gc_->SetBrush(*wxTRANSPARENT_BRUSH);
    wxGraphicsPath path = gc_->CreatePath();
    if (down) {
        path.MoveToPoint(cx - h, cy - h * 0.35);
        path.AddLineToPoint(cx, cy + h * 0.45);
        path.AddLineToPoint(cx + h, cy - h * 0.35);
    } else {
        path.MoveToPoint(cx - h * 0.45, cy - h);
        path.AddLineToPoint(cx + h * 0.35, cy);
        path.AddLineToPoint(cx - h * 0.45, cy + h);
    }
    gc_->StrokePath(path);
}

void Canvas::Text(const wxString& s, int x, int y, const wxFont& f, const wxColour& c)
{
    FlushGc();
    dc_.SetFont(f);
    dc_.SetTextForeground(c);
    dc_.DrawText(s, x, y);
}

wxSize Canvas::Measure(const wxString& s, const wxFont& f)
{
    FlushGc();
    dc_.SetFont(f);
    return dc_.GetTextExtent(s);
}

wxString Ellipsize(Canvas& cv, const wxString& s, const wxFont& f, int maxW)
{
    if (maxW <= 0) return wxEmptyString;
    if (cv.Measure(s, f).x <= maxW) return s;
    wxString out = s;
    const wxString ell(wxUniChar(0x2026));
    while (out.length() > 1 && cv.Measure(out + ell, f).x > maxW)
        out.RemoveLast();
    return out + ell;
}

int DrawPreedit(Canvas& cv, int x, int y, const wxString& preedit, const wxFont& f,
                const wxColour& text, const wxColour& underline)
{
    if (preedit.empty()) return 0;
    const wxSize m = cv.Measure(preedit, f);
    cv.Text(preedit, x, y, f, text);
    // 下划线贴着字底：m.y 是行高，减 1 避免压到下一行像素。
    const int uy = y + m.y - 1;
    cv.Line(x, uy, x + m.x, uy, underline, 1.0);
    return m.x;
}

int PreeditCaretOffset(Canvas& cv, const wxString& preedit, long preeditCaret, const wxFont& f)
{
    const long n = static_cast<long>(preedit.length());
    const size_t cut = static_cast<size_t>(std::clamp<long>(preeditCaret, 0, n));
    if (cut == 0) return 0;
    return cv.Measure(preedit.Left(cut), f).x;
}

// ---------------------------------------------------------------------------
// CaretBlink
// ---------------------------------------------------------------------------

namespace {
constexpr int kCaretBlinkMs = 530;   // 与系统光标默认闪烁周期一致
}

CaretBlink::CaretBlink(std::function<void()> on_toggle)
    : timer_(&handler_), on_toggle_(std::move(on_toggle))
{
    handler_.Bind(wxEVT_TIMER, &CaretBlink::OnTick, this);
}

CaretBlink::~CaretBlink()
{
    timer_.Stop();
    handler_.Unbind(wxEVT_TIMER, &CaretBlink::OnTick, this);
}

void CaretBlink::SetActive(bool on)
{
    if (on == active_) return;
    active_ = on;
    visible_ = true;
    if (on) timer_.StartOnce(kCaretBlinkMs);
    else timer_.Stop();
    if (on_toggle_) on_toggle_();
}

void CaretBlink::Kick()
{
    visible_ = true;
    if (active_) timer_.StartOnce(kCaretBlinkMs);
}

void CaretBlink::OnTick(wxTimerEvent&)
{
    if (!active_) return;
    visible_ = !visible_;
    timer_.StartOnce(kCaretBlinkMs);
    if (on_toggle_) on_toggle_();
}

// ---------------------------------------------------------------------------
// TextSink
// ---------------------------------------------------------------------------

TextSink::~TextSink()
{
    // 兼容层 wxWindow::Destroy() 先递归删子窗、再 delete 自身，所以本 sink 作为成员
    // 析构时 ctrl_ 可能已被父窗删掉；控制句柄在 Bind() 的 DESTROY 事件里置空。
    if (ctrl_) ctrl_->Destroy();
}

void TextSink::Bind(wxWindow* parent)
{
    if (ctrl_ || !parent) return;
    ctrl_ = new wxTextCtrl(parent, wxID_ANY, wxEmptyString, wxDefaultPosition,
                           wxDefaultSize,
                           wxTE_PROCESS_ENTER | wxTE_PROCESS_TAB | wxNO_BORDER |
                               wxTE_NOHIDESEL);
    wxFont tiny = ctrl_->GetFont();
    tiny.SetPixelSize(wxSize(12, 16));
    ctrl_->SetFont(tiny);
    ctrl_->Hide();
    // 组字串变化不是 TEXT 事件：单独回调让宿主重绘，否则预编辑要等到下次其它重绘才出现。
    ctrl_->on_preedit_change = [this] {
        if (ctrl_ && ctrl_->GetParent()) ctrl_->GetParent()->Refresh(false);
    };
    ctrl_->Bind(wxEVT_DESTROY, [this](wxWindowDestroyEvent& e) {
        ctrl_ = nullptr;   // 父窗递归销毁本控件后，析构里别再 Destroy 野指针
        e.Skip();
    });

    ctrl_->Bind(wxEVT_TEXT, [this](wxCommandEvent&) {
        if (!guard_ && on_change) on_change();
    });
    ctrl_->Bind(wxEVT_KEY_DOWN, [this](wxKeyEvent& e) {
        if (on_key && on_key(e)) return;
        e.Skip();
    });
    // 方向键/Shift 扩选/鼠标点击只改选区，不改文本：统一回投以便重绘光标/选区。
    ctrl_->Bind(wxEVT_KEY_UP, [this](wxKeyEvent& e) {
        e.Skip();
        if (!guard_ && on_change) on_change();
    });
    ctrl_->Bind(wxEVT_LEFT_UP, [this](wxMouseEvent& e) {
        e.Skip();
        if (!guard_ && on_change) on_change();
    });
    ctrl_->Bind(wxEVT_KILL_FOCUS, [this](wxFocusEvent& e) {
        e.Skip();
        if (!ctrl_) return;
        wxTextCtrl* c = ctrl_;
        c->CallAfter([this, c] {
            if (ctrl_ == c && wxWindow::FindFocus() != c) c->Hide();
        });
    });
}

void TextSink::ShowAt(const wxRect& caret)
{
    if (!ctrl_) return;
    const wxRect r(caret.x, caret.y, std::max(1, caret.width), std::max(8, caret.height));
    ctrl_->SetSize(r);
    if (!ctrl_->IsShown()) ctrl_->Show();
    ctrl_->Raise();
    // 承接器就摆在插入符处：顺手把候选窗也钉到同一位置，宿主无须各自换算 DPI。
    if (wxWindow* parent = ctrl_->GetParent()) parent->SyncImeCaret(caret.x, caret.y, caret.height);
}

void TextSink::Focus()
{
    if (ctrl_ && wxWindow::FindFocus() != ctrl_) ctrl_->SetFocus();
}

void TextSink::Hide()
{
    if (ctrl_ && ctrl_->IsShown()) ctrl_->Hide();
}

void TextSink::Style(const wxColour& bg, const wxColour& fg, const wxFont& f)
{
    if (!ctrl_) return;
    ctrl_->SetBackgroundColour(bg);
    ctrl_->SetForegroundColour(fg);
    ctrl_->SetFont(f);
    ctrl_->Refresh(false);
}

bool TextSink::IsFocused() const
{
    return ctrl_ && wxWindow::FindFocus() == ctrl_;
}

wxString TextSink::Value() const
{
    return ctrl_ ? ctrl_->GetValue() : wxString();
}

void TextSink::SetValue(const wxString& v)
{
    if (!ctrl_) return;
    guard_ = true;
    ctrl_->ChangeValue(v);
    guard_ = false;
}

long TextSink::InsertionPoint() const
{
    return ctrl_ ? ctrl_->GetInsertionPoint() : 0;
}

bool TextSink::HasPreedit() const { return ctrl_ && ctrl_->HasPreedit(); }

wxString TextSink::Preedit() const { return ctrl_ ? ctrl_->GetPreedit() : wxString(); }

long TextSink::PreeditCaret() const { return ctrl_ ? ctrl_->GetPreeditCaret() : 0; }

long TextSink::SelFrom() const
{
    long a = 0, b = 0;
    if (ctrl_) ctrl_->GetSelection(&a, &b);
    return a;
}

long TextSink::SelTo() const
{
    long a = 0, b = 0;
    if (ctrl_) ctrl_->GetSelection(&a, &b);
    return b;
}

void TextSink::SetInsertion(long pos)
{
    if (!ctrl_) return;
    guard_ = true;
    ctrl_->SetInsertionPoint(pos);
    guard_ = false;
}

void TextSink::SetSelection(long from, long to)
{
    if (!ctrl_) return;
    guard_ = true;
    if (from == to) ctrl_->SetInsertionPoint(from);
    else ctrl_->SetSelection(from, to);
    guard_ = false;
}

void TextSink::SelectAll()
{
    if (!ctrl_) return;
    guard_ = true;
    ctrl_->SelectAll();
    guard_ = false;
}

} // namespace uikit
