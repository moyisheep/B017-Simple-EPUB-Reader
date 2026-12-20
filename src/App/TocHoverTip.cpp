// TocHoverTip.cpp —— 目录悬浮全名提示（单行横向延伸出目录栏）。
#include "TocHoverTip.h"

#include <wx/dcbuffer.h>
#include <wx/dcscreen.h>

#include <algorithm>

namespace {
// 提示窗左右各留 8px 内边距（用户定稿：带宽 = 完整标题实测宽 + 左右各 8px，
// 下限是目录栏行宽；不许出现文字之后的空白拖尾）。显示位置要减回去，
// 保证文字起点与行内文字对齐。
constexpr int kPadX = 8;
}

TocHoverTip::~TocHoverTip()
{
    if (m_frame) {
        m_frame->Destroy();
        m_frame = nullptr;
    }
}

void TocHoverTip::Ensure(wxWindow* owner)
{
    if (m_frame || !owner) return;
    // 父窗口必须是顶层窗口：把面板当 parent 会让这个 frame 变成子窗口、Show() 静默无效
    // （实测 IsShown() 一直为 false，覆盖层根本没出现）。
    m_frame = new wxFrame(wxGetTopLevelParent(owner), wxID_ANY, wxString(), wxDefaultPosition, wxDefaultSize,
                          wxFRAME_NO_TASKBAR | wxSTAY_ON_TOP | wxBORDER_NONE);
    m_frame->SetBackgroundStyle(wxBG_STYLE_PAINT);
    m_frame->Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
        wxAutoBufferedPaintDC dc(m_frame);
        dc.SetBackground(wxBrush(m_bg));
        dc.Clear();
        // 只描右缘与下缘：左侧与行内文字接续、上缘贴着本行，两条线会把提示框变成卡片。
        const wxSize sz = m_frame->GetClientSize();
        dc.SetPen(wxPen(m_border, 1));
        dc.DrawLine(sz.x - 1, 0, sz.x - 1, sz.y - 1);
        dc.DrawLine(0, sz.y - 1, sz.x - 1, sz.y - 1);
        dc.SetFont(m_font);
        dc.SetTextForeground(m_ink);
        const int textH = dc.GetCharHeight();
        // 永远左对齐到 kPadX：band 左缘在行标题起点前 8px，于是文字与行内标题严格同 x，
        // hover 时文字不横移；行宽下限生效时右侧剩下的就是栏自身的留白，不是拖尾。
        const int textX = kPadX;
        dc.DrawText(m_text, textX, (sz.y - textH) / 2);
    });
}

bool TocHoverTip::Visible() const { return m_visible; }

wxRect TocHoverTip::ScreenRect() const { return m_frame ? m_frame->GetScreenRect() : wxRect(); }

int TocHoverTip::PadPx() const { return kPadX; }

// 墨迹宽：先用排版推进宽估一块画布，把文字画上去，再取最右的墨迹列。
// 只在 Show 时算一次（每次 hover 一次，不在绘制路径上），换来宽度口径与视觉一致。
int TocHoverTip::MeasureInkWidth(const wxString& text, const wxFont& font, int* advOut)
{
    int adv = 0;
    int lineH = 0;
    {
        wxScreenDC dc;
        dc.SetFont(font);
        const wxSize e = dc.GetTextExtent(text);
        adv = e.x;
        lineH = e.y;
    }
    if (advOut) *advOut = adv;
    if (adv <= 0 || lineH <= 0) return adv;
    const int w = adv + kPadX * 2;
    const int h = lineH + 4;
    wxBitmap bmp(w, h, 24);
    {
        wxMemoryDC mem(bmp);
        mem.SetBackground(wxBrush(wxColour(255, 255, 255)));
        mem.Clear();
        mem.SetFont(font);
        mem.SetTextForeground(wxColour(0, 0, 0));
        mem.DrawText(text, kPadX, 2);
    }
    const wxImage img = bmp.ConvertToImage();
    const unsigned char* px = img.GetData();
    if (!img.IsOk() || !px) return adv;
    const int iw = img.GetWidth();
    const int ih = img.GetHeight();
    int inkRight = -1;
    for (int x = iw - 1; x >= 0 && inkRight < 0; --x) {
        for (int y = 0; y < ih; ++y) {
            const unsigned char* p = px + (static_cast<size_t>(y) * static_cast<size_t>(iw) +
                                           static_cast<size_t>(x)) * 3;
            if (p[0] < 160 || p[1] < 160 || p[2] < 160) { inkRight = x; break; }
        }
    }
    if (inkRight <= kPadX) return adv;   // 没墨迹（空串/全空白）：退回推进会
    return inkRight - kPadX + 1;
}

bool TocHoverTip::FrameShown() const { return m_frame && m_frame->IsShown(); }

void TocHoverTip::Show(wxWindow* owner, const wxString& text, const wxFont& font, const wxColour& bg,
                       const wxColour& border, const wxColour& ink, const wxPoint& anchor, int bandPx,
                       int minWidth)
{
    if (text.empty() || bandPx <= 0) return;
    m_text = text;
    m_font = font;
    // 底必须完全不透明：设计稿里覆盖层压在正文上透出底下的字，两层字摞在一起比截断更糟。
    m_bg = wxColour(bg.Red(), bg.Green(), bg.Blue());
    m_border = wxColour(border.Red(), border.Green(), border.Blue());
    m_ink = ink;
    m_h = bandPx;

    m_minW = minWidth;
    // 宽度 = 完整标题实测墨迹宽 + 左右各 8px；下限是目录栏行宽（短标题也不许比行短），
    // 上限是「屏宽 − 16px」：一屏装不下的标题**收口 + 尾部省略号**，绝不把结尾甩到屏幕外。
    const wxRect screen = wxDisplay(wxDisplay().GetFromPoint(anchor)).GetGeometry();
    const int maxW = screen.width > 0 ? std::max(32, screen.width - kPadX * 2) : 0;
    m_textW = MeasureInkWidth(text, font, &m_textAdv);
    int want = std::max(std::max(8, m_textW + kPadX * 2), minWidth);
    m_clipped = false;
    if (maxW > 0 && want > maxW) {
        // 超一屏：按字符边界截断（CJK 不能切半个字），再接省略号；宽度按截断后的墨迹收口。
        m_clipped = true;
        const wxString ell(L"\x2026");   // U+2026 省略号（宽字符字面量，避免 UTF-8 双重编码）
        const int ellW = MeasureInkWidth(ell, font, nullptr);
        const int budget = std::max(1, maxW - kPadX * 2 - ellW);
        wxString cut = text;
        int lo = 1;
        int hi = static_cast<int>(cut.length());
        while (lo < hi) {   // 二分找「能放下的最长前缀」
            const int mid = (lo + hi + 1) / 2;
            if (MeasureInkWidth(cut.Left(static_cast<size_t>(mid)), font, nullptr) <= budget) lo = mid;
            else hi = mid - 1;
        }
        size_t n = static_cast<size_t>(lo);
        // 退到字符边界：低位代理/高低位配对处不能切断
        if (n > 1 && n < static_cast<size_t>(cut.length()) && (cut[n] & 0xFC00) == 0xDC00) --n;
        m_text = cut.Left(n) + ell;
        m_textW = MeasureInkWidth(m_text, font, &m_textAdv);
        want = m_textW + kPadX * 2;
    }
    const int w = maxW > 0 ? std::min(want, maxW) : want;
    m_reqW = w;

    Ensure(owner);

    // 右端放不下就整体左移（仍是单行），左端越界就贴边。w ≤ 屏宽 − 16 时两条 clamp 一定收敛。
    int x = anchor.x - kPadX;
    int y = anchor.y;
    if (screen.width > 0 && x + w > screen.GetRight()) x = screen.GetRight() - w;
    if (x < screen.GetLeft()) x = screen.GetLeft();
    if (y + m_h > screen.GetBottom()) y = screen.GetBottom() - m_h;
    if (y < screen.GetTop()) y = screen.GetTop();

    m_frame->SetSize(wxRect(x, y, w, m_h));
    if (!m_frame->IsShown()) {
        m_frame->ShowWithoutActivating();
        if (!m_frame->IsShown()) m_frame->Show(true);   // 兜底：某些 wx 版本该平台实现为空
    }
    m_frame->Refresh(false);
    m_frame->Update();
    m_visible = m_frame->IsShown();
}

void TocHoverTip::Hide()
{
    if (!m_frame) return;
    if (m_frame->IsShown()) m_frame->Hide();
    m_visible = false;
}
