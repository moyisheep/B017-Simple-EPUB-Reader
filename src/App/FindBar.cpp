// FindBar.cpp —— 查找浮层（全自绘）：分段模式 + 圆角输入字段 + 计数 + 全书进度行。
// 文本输入仍由原生文本承接器负责（IME/选区/剪贴板），视觉全部自绘。
#include "HostInternal.h"
#include "../Widgets/Widgets.h"
#include "Draw.h"
#include "Cursor.h"
#include "DesignMetrics.h"
#include "../Core/Theme.h"
#include "../Core/Lang.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <cmath>
#include <string>

namespace ui_portable {

// ---- 查找浮层（全自绘）：分段模式 + 圆角输入字段 + 计数 + 全书进度行 ----
// 文本输入仍由 1px 原生 wxTextCtrl 承接（IME/选区/剪贴板），视觉全部自绘。
namespace {

widgets::Canvas& findbar_scratch_canvas()
{
    static SDL_Surface* surf = SDL_CreateSurface(1, 1, SDL_PIXELFORMAT_RGBA32);
    static widgets::Canvas c(surf, 1.0);
    return c;
}

} // namespace

class FindBarPanel : public widgets::Widget {
public:
    explicit FindBarPanel(widgets::Widget* parent)
        : widgets::Widget(parent, widgets::Rect(0, 0, 384, 200),
                          widgets::kBorderNone | widgets::kWantChars)
        , caret_([this] { invalidate(); })
    {
    }

    widgets::Size best_size() const
    {
        return widgets::Size(S(384), HeaderH() + MetaH() + ListH());
    }

    bool on_event(const SDL_Event& e) override
    {
        switch (e.type) {
        case SDL_EVENT_WINDOW_RESIZED:
            Compute();
            SyncKids();
            invalidate();
            return false;
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (e.button.button == SDL_BUTTON_LEFT) {
                OnClick(widgets::Point(static_cast<int>(e.button.x) - rect().x,
                                       static_cast<int>(e.button.y) - rect().y));
                return true;
            }
            return false;
        case SDL_EVENT_MOUSE_MOTION:
            OnMotion(widgets::Point(static_cast<int>(e.motion.x) - rect().x,
                                    static_cast<int>(e.motion.y) - rect().y));
            return false;
        case SDL_EVENT_WINDOW_MOUSE_LEAVE:
            hover_ = -1;
            invalidate();
            return false;
        default:
            return false;
        }
    }

private:
    int S(int v) const { return static_cast<int>(v * plat::ui_scale_factor() + 0.5); }
    // 两行头：第 1 行整宽输入框，第 2 行按语义分组横排按钮（本章/全书、上一个/下一个、取消）。
    // 单行头时输入框只剩 ~170px，12pt 中文占位提示会被省略成「回â」——这正是
    // 「输入框看不到文字」的来源（实测输入区 120px ≈ 7 个汉字）。
    int HeaderH() const { return S(98); }
    bool MetaShown() const
    {
        return g_host.fbsModeFull &&
               (!g_host.fbsProgressText.empty() || g_host.fbsCancelVisible);
    }
    int MetaH() const { return MetaShown() ? S(30) : 0; }
    bool ListShown() const { return g_host.findHits && g_host.findHits->Queried(); }
    int ListH() const { return ListShown() ? S(112) + S(6) : 0; }

    void Compute()
    {
        const widgets::Size sz = client_size();
        const int pad = S(10), top = S(9);
        const int rowH = S(40);        // 整行中文（12pt）+ 上下内边距
        const int btnH = S(32);
        const int row2 = top + rowH + S(8);
        // 第 1 行：输入框独占整宽。12pt 中文一行约 16px，40px 高留足上下内边距，
        // 长句末尾与光标都不会被裁。
        search_ = widgets::Rect(pad, top, std::max(S(120), sz.x - 2 * pad), rowH);
        // 第 2 行：左侧「本章/全书」分段，其后「上一个/下一个」，右侧「取消」，同一行不换行。
        // 中间组按剩余宽算宽：窄浮层（窗口很窄时浮层会收缩到 200）下方块一起缩，仍不换行；
        // 实在放不下（avail 不够两个最小按钮）就不画，避免与「取消」叠在一起。
        close_ = widgets::Rect(sz.x - pad - S(46), row2, S(46), btnH);
        mode_ = widgets::Rect(pad, row2, std::min(S(132), std::max(S(96), sz.x - 3 * pad - S(46))), btnH);
        const int grpX = (mode_.x + mode_.width) + S(12);
        const int avail = close_.x - S(8) - grpX;
        const int navW = std::clamp((avail - S(6)) / 2, S(40), S(56));
        if (avail >= navW * 2 + S(6)) {
            prev_ = widgets::Rect(grpX, row2, navW, btnH);
            next_ = widgets::Rect((prev_.x + prev_.width) + S(6), row2, navW, btnH);
        } else {
            prev_ = widgets::Rect();
            next_ = widgets::Rect();
        }
        // 字段内右侧清除（×）：有输入时才出现。
        const std::wstring val = g_host.findText ? g_host.findText->Value() : std::wstring();
        clear_ = widgets::Rect();
        if (!val.empty())
            clear_ = widgets::Rect((search_.x + search_.width) - S(28), top + S(10), S(24), rowH - S(20));
        meta_ = widgets::Rect(0, HeaderH(), sz.x, MetaH());
        cancel_ = widgets::Rect();
        if (g_host.fbsCancelVisible) {
            cancel_ = widgets::Rect(sz.x - pad - S(56), HeaderH() + S(4), S(56), S(22));
        }
        list_ = widgets::Rect(pad, HeaderH() + MetaH(), std::max(0, sz.x - 2 * pad), S(112));
    }

    void SyncKids()
    {
        if (!g_host.findHits) return;
        const bool show = ListShown();
        if (show) g_host.findHits->set_rect(list_);
        g_host.findHits->show(show);
    }

    void on_paint(widgets::Canvas& dc) override
    {
        const theme::ThemeTokens& t = theme::current();
        draw::Canvas cv(dc);
        dc.clear(draw::Col(t.find_popup_bg));
        Compute();
        SyncKids();

        const bool focus = g_host.findText && g_host.findText->IsFocused();
        dc.set_pen(draw::Col(focus ? t.find_popup_focus : t.find_popup_border), focus ? 2 : 1);
        dc.stroke_rect(widgets::Rect(0, 0, client_size().x, client_size().y));

        // 模式分段：本章 / 全书
        cv.Round(mode_, S(design_metrics::kRadius8), draw::Col(t.track_bg));
        const int segW = mode_.width / 2;
        const std::wstring seg[2] = { tr_label("ui.find.mode_chapter"),
                                  tr_label("ui.find.mode_full") };
        const widgets::Color onAccent = draw::OnAccent(t);
        const widgets::Font f = draw::FontPx(design_metrics::kFontControl);
        for (int i = 0; i < 2; ++i) {
            const bool on = (i == 1) == g_host.fbsModeFull;
            const widgets::Rect r(mode_.x + i * segW, mode_.y, segW, mode_.height);
            if (on) cv.Round(widgets::Rect(r.x + S(2), r.y + S(2), r.width - S(4), r.height - S(4)), S(design_metrics::kRadius6), draw::Col(t.accent));
            else if (hover_ == i) cv.Round(widgets::Rect(r.x + S(2), r.y + S(2),
                                                  r.width - S(4), r.height - S(4)), S(design_metrics::kRadius6), draw::Col(t.hover_bg));
            const std::wstring& s = seg[i];
            cv.Text(s, r.x + (r.width - cv.Measure(s, f).x) / 2,
                    r.y + (r.height - cv.Measure(s, f).y) / 2, f,
                    on ? onAccent : draw::Col(t.text_secondary));
        }

        // 上一个 / 下一个：与「取消」同款胶囊，hover 用强调色描边。
        for (int i = 0; i < 2 && !prev_.empty(); ++i) {
            const widgets::Rect& r = i == 0 ? prev_ : next_;
            const int hot = (i == 0 ? 5 : 6);
            const bool on = hover_ == hot;
            cv.Round(r, S(design_metrics::kRadius8), draw::Col(on ? t.hover_bg : t.find_popup_bg));
            cv.RoundStroke(r, S(design_metrics::kRadius8), draw::Col(on ? t.accent : t.border_control), on ? 1.5 : 1.1);
            const std::wstring s2 = tr_label(i == 0 ? "ui.find.prev" : "ui.find.next");
            cv.Text(s2, r.x + (r.width - cv.Measure(s2, f).x) / 2,
                    r.y + (r.height - cv.Measure(s2, f).y) / 2, f,
                    draw::Col(on ? t.text_primary : t.text_secondary));
        }

        // 输入字段（12pt：原 10.5 在 125% 缩放下偏小，选中/光标都难辨认）
        cv.Round(search_, S(design_metrics::kRadius8), draw::Col(t.window_bg));
        cv.RoundStroke(search_, S(design_metrics::kRadius8), draw::Col(focus ? t.find_popup_focus : t.border_control), focus ? design_metrics::kFocusRingWidth : 1.0);
        const std::wstring val = g_host.findText ? g_host.findText->Value() : std::wstring();
        const long caret = g_host.findText
            ? std::clamp<long>(g_host.findText->InsertionPoint(), 0,
                               static_cast<long>(val.length()))
            : 0;
        // 光标：聚焦才闪烁；值/插入点变化视为活动，重置为可见。
        caret_.SetActive(focus);
        if (val != lastVal_ || caret != lastCaret_) {
            lastVal_ = val;
            lastCaret_ = caret;
            caret_.Kick();
        }
        const widgets::Font ff = draw::FontPx(design_metrics::kFontSection);
        const int padX = S(12);
        const int ty = search_.y + (search_.height - cv.Measure(L"X", ff).y) / 2;
        const int countW = g_host.findCountText.empty()
            ? 0 : cv.Measure(g_host.findCountText, draw::FontPx(design_metrics::kFontMeta)).x + S(10);
        const int clearW = clear_.empty() ? 0 : clear_.width + S(2);
        const int textMaxW = std::max(0, search_.width - padX * 2 - countW - clearW);
        long a = 0, b = 0;
        if (g_host.findText) { a = g_host.findText->SelFrom(); b = g_host.findText->SelTo(); }
        // 文本超宽时按插入点水平滚动：直接 Ellipsize 会从头部截断并把光标钳到
        // 右缘，看起来像“光标停在末尾”，与实际编辑位置脱节。
        const int fullW = val.empty() ? 0 : cv.Measure(val, ff).x;
        const int caretPx = cv.Measure(val.substr(0, static_cast<size_t>(caret)), ff).x;
        const int baseX = search_.x + padX;
        textOff_ = 0;
        if (fullW > textMaxW)
            textOff_ = std::clamp(caretPx - textMaxW + S(8), 0, fullW - textMaxW);
        // 组字（IME 预编辑）状态先取：空输入框里组字时不能同时画占位提示，否则两串字重叠。
        const std::wstring preedit = g_host.findText ? g_host.findText->Preedit() : std::wstring();
        if (val.empty() && preedit.empty()) {
            const std::wstring hint = tr_label("ui.find.hint");
            cv.Text(draw::Ellipsize(dc, hint, textMaxW), baseX, ty, ff,
                    draw::Col(t.text_secondary));
        } else {
            if (a != b) {
                int sx = baseX - textOff_ + cv.Measure(val.substr(0, static_cast<size_t>(std::min(a, b))), ff).x;
                int ex = baseX - textOff_ + cv.Measure(val.substr(0, static_cast<size_t>(std::max(a, b))), ff).x;
                sx = std::clamp(sx, baseX, baseX + textMaxW);
                ex = std::clamp(ex, baseX, baseX + textMaxW);
                if (ex > sx)
                    cv.Round(widgets::Rect(sx, search_.y + S(6), ex - sx, search_.height - S(12)), S(design_metrics::kRadius3), draw::Col(t.accent_soft));
            }
            dc.set_clip(widgets::Rect(baseX, search_.y + S(4), textMaxW, search_.height - S(8)));
            cv.Text(val, baseX - textOff_, ty, ff, draw::Col(t.text_primary));
            dc.clear_clip();
        }
        // 组字（IME 预编辑）：未提交的串画在插入符处并加下划线，插入符顺延到组字光标之后。
        int caretAdvance = 0;
        if (!preedit.empty()) {
            const int px = baseX - textOff_ + caretPx;
            dc.set_clip(widgets::Rect(baseX, search_.y + S(4), textMaxW, search_.height - S(8)));
            draw::DrawPreedit(cv.canvas(), px, ty, preedit, ff, draw::Col(t.text_primary),
                               draw::Col(t.accent));
            dc.clear_clip();
            caretAdvance = draw::PreeditCaretOffset(
                cv.canvas(), preedit,
                g_host.findText ? g_host.findText->PreeditCaret() : 0, ff);
        }
        // 自绘光标：原生承接器前景=背景（隐藏字形，系统 caret 也随之不可见），
        // 竖线由本层绘制并闪烁；空输入框同样显示，避免“点进搜索框看不到光标”。
        // 组字期间固定显示（不闪烁），并把候选窗钉到组字光标处。
        if (focus) {
            int cxp = baseX - textOff_ + caretPx + caretAdvance;
            cxp = std::clamp(cxp, baseX, baseX + std::max(1, textMaxW) - S(1));
            if (caret_.Visible() || !preedit.empty()) {
                cv.Line(cxp, search_.y + S(8), cxp, (search_.y + search_.height) - S(8),
                        draw::Col(t.text_primary), 1.6);
            }
        }
        if (!g_host.findCountText.empty()) {
            const widgets::Font fc = draw::FontPx(design_metrics::kFontMeta);
            const int cx = clear_.empty() ? (search_.x + search_.width) - S(9)
                                            : clear_.x - S(8);
            cv.Text(g_host.findCountText,
                    cx - cv.Measure(g_host.findCountText, fc).x,
                    search_.y + (search_.height - cv.Measure(L"X", fc).y) / 2,
                    fc, draw::Col(t.text_secondary));
        }
        // 清除（×）：有输入时出现的行内小按钮，点一下清空并回到输入状态。
        if (!clear_.empty()) {
            if (hover_ == 4) cv.Round(clear_, S(design_metrics::kRadius6), draw::Col(t.hover_bg));
            const int cx = clear_.x + clear_.width / 2;
            const int cy = clear_.y + clear_.height / 2;
            const int r2 = S(4);
            const widgets::Color xc = draw::Col(hover_ == 4 ? t.text_primary : t.text_secondary);
            cv.Line(cx - r2, cy - r2, cx + r2, cy + r2, xc, 1.5);
            cv.Line(cx - r2, cy + r2, cx + r2, cy - r2, xc, 1.5);
        }

        // 取消：关闭查找浮层（与 Esc 同语义，全书扫描一并终止）。
        {
            const bool hot = hover_ == 3;
            if (hot) cv.Round(close_, S(design_metrics::kRadius8), draw::Col(t.hover_bg));
            const std::wstring s = tr_label("ui.find.cancel");
            cv.Text(s, close_.x + (close_.width - cv.Measure(s, f).x) / 2,
                    close_.y + (close_.height - cv.Measure(s, f).y) / 2, f,
                    draw::Col(hot ? t.text_primary : t.text_secondary));
        }

        // 全书扫描进度行 + 取消胶囊
        if (MetaShown()) {
            const widgets::Font fm = draw::FontPx(design_metrics::kFontBody);
            if (!g_host.fbsProgressText.empty()) {
                int right = client_size().x - S(10);
                if (g_host.fbsCancelVisible) right = cancel_.x - S(8);
                // 进度行横跨浮层整宽（与左侧内边距对齐）：字段列宽度只有 ~130px，
                // 沿字段左沿起排会让计数被省略号吃掉。
                const int left = S(10);
                cv.Text(draw::Ellipsize(dc, g_host.fbsProgressText,
                                         std::max(0, right - left)),
                        left, meta_.y + (meta_.height - cv.Measure(L"X", fm).y) / 2,
                        fm, draw::Col(t.text_secondary));
            }
            if (g_host.fbsCancelVisible) {
                cv.Round(cancel_, S(design_metrics::kRadius6), draw::Col(t.find_popup_bg));
                cv.RoundStroke(cancel_, S(design_metrics::kRadius6), draw::Col(hover_ == 2 ? t.accent : t.border_control), hover_ == 2 ? 1.5 : 1.1);
                const std::wstring s = tr_label("ui.find.cancel");
                cv.Text(s, cancel_.x + (cancel_.width - cv.Measure(s, fm).x) / 2,
                        cancel_.y + (cancel_.height - cv.Measure(s, fm).y) / 2,
                        fm, draw::Col(hover_ == 2 ? t.text_primary : t.text_secondary));
            }
        }

        PositionSink();
    }

    void PositionSink()
    {
        if (!g_host.findText || !visible()) return;
        const widgets::Font f = draw::FontPx(design_metrics::kFontSection);
        g_host.findText->Style(draw::Col(theme::current().window_bg),
                               draw::Col(theme::current().window_bg), f);
        const std::wstring val = g_host.findText->Value();
        const long caret = std::clamp<long>(g_host.findText->InsertionPoint(), 0,
                                            static_cast<long>(val.size()));
        widgets::Canvas& dc = findbar_scratch_canvas();
        dc.set_font(f);
        int x = search_.x + S(12) + dc.measure_text(val.substr(0, static_cast<size_t>(caret))).x;
        x = std::clamp(x, search_.x + S(8), search_.x + search_.width - S(10));
        const int fh = std::max(S(18), dc.measure_text(L"X").y);
        const int y = search_.y + (search_.height - fh) / 2;
        // 承接器落在光标列左侧 1px：自绘光标线（x 处）不被这个 1px 子窗盖住。
        g_host.findText->ShowAt(widgets::Rect(std::max(search_.x + S(4), x - 1), y, 1, fh));
    }

    void Refocus()
    {
        if (g_host.findText) {
            g_host.findText->Focus();
            PositionSink();
        }
        invalidate();
    }

    void OnMotion(const widgets::Point& p)
    {
        Compute();
        int h = -1;
        const int segW = mode_.width / 2;
        if (mode_.contains(p)) h = p.x < mode_.x + segW ? 0 : 1;
        else if (g_host.fbsCancelVisible && cancel_.contains(p)) h = 2;
        else if (close_.contains(p)) h = 3;
        else if (!clear_.empty() && clear_.contains(p)) h = 4;
        else if (!prev_.empty() && prev_.contains(p)) h = 5;
        else if (!next_.empty() && next_.contains(p)) h = 6;
        if (h != hover_) { hover_ = h; invalidate(); }
        const bool hand = mode_.contains(p) || close_.contains(p) ||
                          (!prev_.empty() && prev_.contains(p)) ||
                          (!next_.empty() && next_.contains(p)) ||
                          (!clear_.empty() && clear_.contains(p)) ||
                          (g_host.fbsCancelVisible && cancel_.contains(p));
        cursor::Set(this, hand ? cursor::Shape::Hand
                                    : (search_.contains(p) ? cursor::Shape::IBeam : cursor::Shape::Arrow));
    }

    void OnClick(const widgets::Point& p)
    {
        Compute();
        const int segW = mode_.width / 2;
        if (mode_.contains(p)) {
            const bool full = p.x >= mode_.x + segW;
            if (full != g_host.fbsModeFull) {
                g_host.fbsModeFull = full;
                if (full) {
                    start_fullbook_impl();
                } else {
                    cancel_fullbook_impl();
                    run_find_impl();
                }
            }
            Refocus();
            return;
        }
        if ((!prev_.empty() && prev_.contains(p)) || (!next_.empty() && next_.contains(p))) {
            find_next_impl(next_.contains(p));
            Refocus();
            return;
        }
        if (close_.contains(p)) {
            close_find_bar_impl();
            return;
        }
        if (g_host.fbsCancelVisible && cancel_.contains(p)) {
            cancel_fullbook_impl();
            Refocus();
            return;
        }
        if (!clear_.empty() && clear_.contains(p)) {
            if (g_host.findText) g_host.findText->SetValue(std::wstring());
            run_find_impl();
            if (g_host.findBar) g_host.findBar->invalidate();
            Refocus();
            return;
        }
        if (search_.contains(p)) {
            if (g_host.findText) {
                const widgets::Font f = draw::FontPx(design_metrics::kFontSection);
                widgets::Canvas& dc = findbar_scratch_canvas();
                dc.set_font(f);
                const std::wstring val = g_host.findText->Value();
                // 点击处换算成内容坐标：加上绘制时的水平滚动量。
                const int rel = p.x - search_.x - S(12) + textOff_;
                long best = 0;
                int bestD = 1 << 30;
                for (long i = 0; i <= static_cast<long>(val.size()); ++i) {
                    const int d = std::abs(dc.measure_text(val.substr(0, static_cast<size_t>(i))).x - rel);
                    if (d < bestD) { bestD = d; best = i; }
                }
                g_host.findText->SetInsertion(best);
            }
            Refocus();
            return;
        }
        Refocus();
    }

    widgets::Rect mode_, search_, meta_, cancel_, clear_, close_, list_, prev_, next_;
    int hover_ = -1;
    int textOff_ = 0;            // 输入文本的水平滚动量（保证插入点可见）
    std::wstring lastVal_;           // 上次绘制的值/插入点：变化时重置光标闪烁
    long lastCaret_ = -1;
    draw::CaretBlink caret_;
};


// 工厂：宿主契约文件只需要 widgets::Widget*，不必看到类定义。
widgets::Widget* create_find_bar(widgets::Widget* parent) { return new FindBarPanel(parent); }

}  // namespace ui_portable
