// FontPicker.cpp —— 字体选择：全 SDL3 自绘界面（无 HTML / litehtml）。
//
// 搜索框 + 字体列表 + 实时预览 + 覆盖开关 + 确定/取消，全部由 widgets::Canvas 绘制；
// 搜索输入经 widgets::TextInput 承接 IME。字体族由 plat::list_font_families()
// （SDL_EnumerateDirectory + FreeType）给出，三平台同源。
#include "HostInternal.h"
#include "Draw.h"
#include "SettingsWindow.h"
#include "../Platform/Platform.h"   // plat::ui_scale_factor：离屏导出按设备像素分配位图
#include "../Widgets/ScreenCoords.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <set>
#include <string>
#include <vector>

#include "../Core/Lang.h"
#include "../Core/Theme.h"
#include "DesignMetrics.h"

namespace ui_portable {

namespace {

using draw::U8;
using draw::ToU8;
using draw::Col;

std::string Tr(const char* key, const char* def)
{
    return std::string(lang::tr_or(key, def));
}

widgets::Widget* g_fontDlg = nullptr;
std::vector<std::wstring> s_fontFaces;
std::string s_fontQuery;
std::string s_fontSel;

std::wstring lower_w(const std::wstring& s)
{
    std::wstring out = s;
    for (wchar_t& c : out)
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    return out;
}

// 字体对话框的两个落点：Body = 正文字体族（g_cfg.font_name）；Ui = 界面字体族
// （g_cfg.ui_font_family，SIMP-123：菜单栏/目录栏/状态栏/弹出菜单/设置页…）。
enum class FontPickerTarget { Body, Ui };

void close_font_dialog_now();   // 关窗并释放（窗口关闭事件 / OK / 取消 共用）

class FontPickerPanel : public widgets::Widget {
public:
    FontPickerPanel(widgets::Widget* parent, FontPickerTarget target)
        : widgets::Widget(parent, widgets::Rect(0, 0, 520, 640),
                          widgets::kWantChars | widgets::kTopLevel)
        , caret_([this] { invalidate(); })
        , target_(target)
    {
        sink_.Bind(this);
        sink_.on_change = [this] { OnQueryChanged(); };
        sink_.on_key = [this](const SDL_Event& e) { return OnSinkKey(e); };
        override_ = target_ == FontPickerTarget::Body && g_cfg.body_font_family_override;
        Refilter();
    }

    void FocusSearch()
    {
        // 前景=背景：承接器只保留 1px 的字符切片，编辑位置由面板自绘光标表达。
        sink_.Style(FieldBg(), FieldBg(), draw::FontPx(design_metrics::kFontControl));
        sink_.SetInsertion(static_cast<long>(sink_.Value().size()));
        invalidate();
        UpdateSinkCaret();
        sink_.Focus();
    }

    void SetQuery(const std::string& q)
    {
        sink_.SetValue(U8(q));
        OnQueryChanged();
    }

    void RenderForDump(draw::Canvas& cv, const std::string& query)
    {
        if (query != "@live") SetQuery(query);   // @live：保留输入框现值（IME 采帧用）
        LayoutForSize();
        hoverRow_ = -1;
        RenderTo(cv);
    }

    widgets::Size client_size_hint() const { return client_size(); }

    void on_paint(widgets::Canvas& c) override
    {
        draw::Canvas cv(c);
        RenderTo(cv);
    }

    bool on_event(const SDL_Event& e) override
    {
        switch (e.type) {
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            close_font_dialog_now();   // 含 delete this：之后不得再触碰成员
            return true;
        case SDL_EVENT_KEY_DOWN:
            if (e.key.key == SDLK_ESCAPE) {
                Cancel();
                return true;
            }
            return false;
        case SDL_EVENT_WINDOW_RESIZED:
            LayoutForSize();
            invalidate();
            return false;
        case SDL_EVENT_MOUSE_MOTION: {
            const widgets::Point p(static_cast<int>(e.motion.x),
                                   static_cast<int>(e.motion.y));
            OnMotion(p);
            return false;
        }
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (e.button.button == SDL_BUTTON_LEFT) {
                const widgets::Point p(static_cast<int>(e.button.x),
                                       static_cast<int>(e.button.y));
                OnLeftUp(p);
                return true;
            }
            return false;
        case SDL_EVENT_MOUSE_WHEEL: {
            const widgets::Point p(static_cast<int>(e.wheel.mouse_x),
                                   static_cast<int>(e.wheel.mouse_y));
            OnWheel(p, e.wheel.y);
            return true;
        }
        case SDL_EVENT_WINDOW_MOUSE_LEAVE:
            hoverRow_ = -1;
            invalidate();
            return false;
        default:
            return false;
        }
    }

private:
    int S(int v) const
    {
        return v;
    }

    bool override_ = false;
    FontPickerTarget target_ = FontPickerTarget::Body;

    widgets::Color FieldBg() const { return Col(theme::current().window_bg); }

    void LayoutForSize()
    {
        const widgets::Size sz = client_size();
        const int m = S(24);
        searchRect_ = widgets::Rect(m, S(76), std::max(S(100), sz.x - m * 2), S(38));
        footerH_ = S(76);
        previewRect_ = widgets::Rect(m, sz.y - footerH_ - S(106), std::max(0, sz.x - m * 2), S(92));
        listRect_ = widgets::Rect(m, S(130), std::max(0, sz.x - m * 2),
                                  std::max(S(40), previewRect_.y - S(18) - S(130)));
        checkRect_ = widgets::Rect(m, sz.y - footerH_ + S(8), S(20), S(20));
        okRect_ = widgets::Rect(sz.x - m - S(92), sz.y - footerH_ + S(4), S(92), S(38));
        cancelRect_ = widgets::Rect(okRect_.x - S(12) - S(92), okRect_.y, S(92), S(38));
        top_ = std::clamp(top_, 0, MaxTop());
    }

    int RowH() const { return S(42); }
    int VisRows() const { return std::max(1, listRect_.height / RowH()); }
    int MaxTop() const { return std::max(0, static_cast<int>(filtered_.size()) - VisRows()); }

    void Refilter()
    {
        const std::wstring q = lower_w(U8(s_fontQuery));
        filtered_.clear();
        for (std::size_t i = 0; i < s_fontFaces.size(); ++i) {
            if (!q.empty() && lower_w(s_fontFaces[i]).find(q) == std::wstring::npos) continue;
            filtered_.push_back(static_cast<int>(i));
        }
        top_ = std::clamp(top_, 0, MaxTop());
        if (!s_fontSel.empty()) {
            selPos_ = -1;
            for (std::size_t i = 0; i < filtered_.size(); ++i)
                if (ToU8(s_fontFaces[static_cast<size_t>(filtered_[i])]) == s_fontSel) {
                    selPos_ = static_cast<int>(i);
                    break;
                }
            if (selPos_ >= 0) EnsureVisible(selPos_);
        }
    }

    void EnsureVisible(int pos)
    {
        if (pos < 0) return;
        if (pos < top_) top_ = pos;
        else if (pos >= top_ + VisRows()) top_ = pos - VisRows() + 1;
        top_ = std::clamp(top_, 0, MaxTop());
    }

    void OnQueryChanged()
    {
        s_fontQuery = ToU8(sink_.Value());
        top_ = 0;
        Refilter();
        UpdateSinkCaret();
        invalidate();
    }

    bool OnSinkKey(const SDL_Event& e)
    {
        if (e.type != SDL_EVENT_KEY_DOWN) return false;
        const SDL_Keycode key = e.key.key;
        if (key == SDLK_UP || key == SDLK_DOWN) {
            MoveSelection(key == SDLK_UP ? -1 : 1);
            return true;
        }
        if (key == SDLK_RETURN || key == SDLK_KP_ENTER) { Apply(); return true; }
        if (key == SDLK_ESCAPE) { Cancel(); return true; }
        if (key == SDLK_TAB) return true;   // 唯一输入位：吞掉 Tab，避免焦点逃逸
        return false;
    }

    void MoveSelection(int delta)
    {
        if (filtered_.empty()) return;
        int pos = selPos_ >= 0 ? selPos_ : (delta > 0 ? -1 : 0);
        pos = std::clamp(pos + delta, 0, static_cast<int>(filtered_.size()) - 1);
        selPos_ = pos;
        s_fontSel = ToU8(s_fontFaces[static_cast<size_t>(filtered_[static_cast<size_t>(pos)])]);
        EnsureVisible(pos);
        invalidate();
    }

    void OnMotion(const widgets::Point& p)
    {
        int row = -1;
        if (listRect_.contains(p)) {
            const int idx = top_ + (p.y - listRect_.y) / RowH();
            if (idx >= 0 && idx < static_cast<int>(filtered_.size())) row = idx;
        }
        if (row != hoverRow_) { hoverRow_ = row; invalidate(); }

        const bool hotDone = doneRectHot(p);
        if (hotDone != doneHot_) { doneHot_ = hotDone; invalidate(); }
    }

    bool doneRectHot(const widgets::Point& p) const
    {
        return okRect_.contains(p) || cancelRect_.contains(p) ||
               (target_ == FontPickerTarget::Body && checkRect_.contains(p));
    }

    void OnWheel(const widgets::Point& p, float dy)
    {
        if (!listRect_.contains(p) || dy == 0.0f) return;
        const int step = (dy > 0.0f ? -1 : 1) * std::max(1, static_cast<int>(std::lround(std::fabs(dy))));
        top_ = std::clamp(top_ + step, 0, MaxTop());
        invalidate();
    }

    void OnLeftUp(const widgets::Point& p)
    {
        if (okRect_.contains(p)) { Apply(); return; }
        if (cancelRect_.contains(p)) { Cancel(); return; }
        if (target_ == FontPickerTarget::Body && checkRect_.contains(p)) {
            override_ = !override_;
            FocusSearch();
            invalidate();
            return;
        }
        if (searchRect_.contains(p)) {
            const widgets::Font f = draw::FontPx(design_metrics::kFontControl);
            SDL_Surface* scratch = SDL_CreateSurface(1, 1, SDL_PIXELFORMAT_RGBA32);
            widgets::Canvas wc(scratch, 1.0);
            draw::Canvas cv(wc);
            const std::wstring val = sink_.Value();
            const int x = p.x - searchRect_.x - S(12);
            long best = 0;
            int bestD = 1 << 30;
            for (long i = 0; i <= static_cast<long>(val.size()); ++i) {
                const int d = std::abs(cv.Measure(val.substr(0, static_cast<size_t>(i)), f).x - x);
                if (d < bestD) { bestD = d; best = i; }
            }
            if (scratch) SDL_DestroySurface(scratch);
            sink_.SetInsertion(best);
            FocusSearch();
            return;
        }
        if (listRect_.contains(p)) {
            const int idx = top_ + (p.y - listRect_.y) / RowH();
            if (idx >= 0 && idx < static_cast<int>(filtered_.size())) {
                selPos_ = idx;
                s_fontSel = ToU8(s_fontFaces[static_cast<size_t>(filtered_[static_cast<size_t>(idx)])]);
                FocusSearch();   // 搜索框保持输入焦点，点击列表不打断连续过滤
                invalidate();
            }
        }
    }

    void Apply()
    {
        if (s_fontSel.empty()) return;
        if (target_ == FontPickerTarget::Ui) {
            g_cfg.ui_font_family = s_fontSel;
            apply_ui_font();       // 推给平台层并让界面窗口按新字体重绘（不碰正文）
            g_cfg.save_global();
            Cancel();
            return;
        }
        g_cfg.font_name = s_fontSel;
        g_cfg.body_font_family_override = override_;
        g_cfg.save_global();
        render_current_chapter();
        Cancel();
    }

    void Cancel()
    {
        if (g_fontDlg) g_fontDlg->close();
    }

    void RenderTo(draw::Canvas& cv)
    {
        LayoutForSize();
        const widgets::Size sz = client_size();
        const theme::ThemeTokens& t = theme::current();
        cv.Rect(widgets::Rect(0, 0, sz.x, sz.y), Col(t.window_bg));

        // 标题与统计
        {
            widgets::Font titleFont = draw::FontPx(design_metrics::kFontSection, true);
            titleFont.px = std::max(12, S(20));
            const std::string caption = target_ == FontPickerTarget::Ui
                ? Tr("dlg.font.ui_caption", "界面字体")
                : Tr("dlg.font.caption", "字体");
            cv.Text(U8(caption), S(24), S(20), titleFont, Col(t.text_primary));
        }
        const std::wstring count = draw::Format(L"%d / %d ", static_cast<int>(filtered_.size()),
                                                static_cast<int>(s_fontFaces.size())) +
                                   U8(Tr("dlg.font.available", "可用字体"));
        const widgets::Font fSmall = draw::FontPx(design_metrics::kFontMeta);
        cv.Text(count, sz.x - S(24) - cv.Measure(count, fSmall).x, S(28), fSmall,
                Col(t.text_secondary));

        DrawSearch(cv, t);
        DrawSearchCaret(cv, t);
        DrawList(cv, t);
        DrawPreview(cv, t);
        DrawFooter(cv, t);
        UpdateSinkCaret();
    }

    void DrawSearch(draw::Canvas& cv, const theme::ThemeTokens& t)
    {
        cv.Round(searchRect_, S(design_metrics::kRadius8), FieldBg());
        cv.RoundStroke(searchRect_, S(design_metrics::kRadius8), Col(t.focus_ring),
                       design_metrics::kFocusRingWidth);
        const std::wstring val = sink_.Value();
        const widgets::Font f = draw::FontPx(design_metrics::kFontControl);
        const int pad = S(12);
        const int ty = searchRect_.y + (searchRect_.height - cv.Measure(L"X", f).y) / 2;
        if (val.empty()) {
            cv.Text(U8(Tr("dlg.font.search", "搜索字体…")), searchRect_.x + pad, ty, f,
                    Col(t.text_secondary));
        } else {
            const long a = sink_.SelFrom(), b = sink_.SelTo();
            if (a != b) {
                const int sx = searchRect_.x + pad +
                               cv.Measure(val.substr(0, static_cast<size_t>(std::min<long>(a, b))), f).x;
                const int ex = searchRect_.x + pad +
                               cv.Measure(val.substr(0, static_cast<size_t>(std::max<long>(a, b))), f).x;
                cv.Round(widgets::Rect(sx, searchRect_.y + S(6), std::max(1, ex - sx),
                                       searchRect_.height - S(12)),
                         S(design_metrics::kRadius3), Col(t.accent_soft));
            }
            cv.Text(draw::Ellipsize(cv, val, f, searchRect_.width - pad * 2), searchRect_.x + pad, ty, f,
                    Col(t.text_primary));
        }
    }

    void DrawList(draw::Canvas& cv, const theme::ThemeTokens& t)
    {
        const widgets::Font f = draw::FontPx(design_metrics::kFontControl);
        const widgets::Font fSel = draw::FontPx(design_metrics::kFontControl, true);
        if (filtered_.empty()) {
            const std::wstring msg = U8(Tr("dlg.font.no_match", "没有匹配的字体"));
            const widgets::Size ext = cv.Measure(msg, f);
            cv.Text(msg, listRect_.x + std::max(0, (listRect_.width - ext.x) / 2),
                    listRect_.y + std::max(S(8), (listRect_.height - ext.y) / 2), f,
                    Col(t.text_secondary));
            return;
        }

        for (int i = top_; i < static_cast<int>(filtered_.size()); ++i) {
            const int y = listRect_.y + (i - top_) * RowH();
            if (y >= listRect_.y + listRect_.height) break;
            const widgets::Rect row(listRect_.x, y, listRect_.width, RowH());
            const bool sel = i == selPos_;
            const bool hot = !sel && i == hoverRow_;
            if (sel) {
                cv.Round(widgets::Rect(row.x, row.y + S(2), row.width, row.height - S(4)),
                         S(design_metrics::kRadius8), Col(t.accent_soft));
                cv.Round(widgets::Rect(row.x + S(4), row.y + S(10), S(3), row.height - S(20)),
                         S(3) / 2.0, Col(t.accent));
            } else if (hot) {
                cv.Round(widgets::Rect(row.x, row.y + S(2), row.width, row.height - S(4)),
                         S(design_metrics::kRadius8), Col(t.hover_bg));
            }
            const std::wstring name = s_fontFaces[static_cast<size_t>(filtered_[static_cast<size_t>(i)])];
            cv.Text(draw::Ellipsize(cv, name, f, row.width - S(40)), row.x + S(22),
                    row.y + (row.height - cv.Measure(name, f).y) / 2, sel ? fSel : f,
                    Col(sel ? t.text_primary : t.text_secondary));
        }

        // 细滚动条
        if (MaxTop() > 0) {
            const int x = listRect_.x + listRect_.width + S(4);
            const int h = listRect_.height;
            const int thumbH =
                std::max(S(30), h * VisRows() / std::max(1, static_cast<int>(filtered_.size())));
            const int span = std::max(1, h - thumbH);
            const int ty = listRect_.y + span * top_ / std::max(1, MaxTop());
            cv.Round(widgets::Rect(x, listRect_.y, S(5), h), S(5) / 2.0, Col(t.track_bg));
            cv.Round(widgets::Rect(x, ty, S(5), thumbH), S(5) / 2.0, Col(t.border));
        }
    }

    void DrawPreview(draw::Canvas& cv, const theme::ThemeTokens& t)
    {
        cv.Round(previewRect_, S(design_metrics::kRadius12), Col(t.status_bg));
        cv.RoundStroke(previewRect_, S(design_metrics::kRadius12), Col(t.border), 1.0);

        const std::wstring sample = U8(Tr("dlg.font.preview_text",
            "The quick brown fox jumps over the lazy dog. 0123456789 汉字预览"));
        const int previewPx = std::max(12, S(20));
        widgets::Font f = draw::FontPx(design_metrics::kFontSection);
        f.px = previewPx;
        if (!s_fontSel.empty()) {
            const std::wstring face = U8(s_fontSel);
            if (!face.empty()) {
                f.face = face;
                f.px = previewPx;
            }
        }
        const int pad = S(18);
        const int ty = previewRect_.y + S(16);
        cv.Text(draw::Ellipsize(cv, sample, f, previewRect_.width - pad * 2), previewRect_.x + pad, ty,
                f, Col(t.text_primary));
        const widgets::Font fName = draw::FontPx(design_metrics::kFontMeta);
        const std::wstring name = s_fontSel.empty() ? U8(Tr("dlg.font.none_selected", "未选择字体"))
                                                    : U8(s_fontSel);
        cv.Text(draw::Ellipsize(cv, name, fName, previewRect_.width - pad * 2), previewRect_.x + pad,
                previewRect_.y + previewRect_.height - S(30), fName, Col(t.text_secondary));
    }

    void DrawFooter(draw::Canvas& cv, const theme::ThemeTokens& t)
    {
        const widgets::Font f = draw::FontPx(design_metrics::kFontControl);
        // 「覆盖书内字体族」只对正文字体有意义；界面字体（Ui）不显示该开关。
        const std::wstring label = target_ == FontPickerTarget::Ui
            ? U8(Tr("dlg.font.ui_hint", "作用于菜单栏、目录栏、状态栏、弹出菜单与设置页等界面文字"))
            : U8(Tr("dlg.prefs.override_font",
                    "覆盖书内字体族（强制使用所选系统字体）"));
        if (target_ == FontPickerTarget::Body) {
            if (override_) {
                cv.Round(checkRect_, S(design_metrics::kRadius6), Col(t.accent));
                cv.Checkmark(checkRect_.x, checkRect_.y, checkRect_.width, checkRect_.height,
                             draw::OnAccent(t), S(2));
            } else {
                cv.Round(checkRect_, S(design_metrics::kRadius6), Col(t.window_bg));
                cv.RoundStroke(checkRect_, S(design_metrics::kRadius6), Col(t.border_control), 1.2);
            }
            cv.Text(draw::Ellipsize(cv, label, f, cancelRect_.x - (checkRect_.x + checkRect_.width) - S(24)),
                    checkRect_.x + checkRect_.width + S(10),
                    checkRect_.y + (checkRect_.height - cv.Measure(label, f).y) / 2, f,
                    Col(t.text_primary));
        } else {
            cv.Text(draw::Ellipsize(cv, label, f, cancelRect_.x - checkRect_.x - S(24)),
                    checkRect_.x,
                    checkRect_.y + (checkRect_.height - cv.Measure(label, f).y) / 2, f,
                    Col(t.text_secondary));
        }

        // 取消（描边）
        cv.Round(cancelRect_, S(design_metrics::kRadius8), Col(t.window_bg));
        cv.RoundStroke(cancelRect_, S(design_metrics::kRadius8),
                       Col(doneHot_ ? t.accent : t.border_control), doneHot_ ? 1.5 : 1.1);
        {
            const std::wstring s = U8(Tr("dlg.cancel", "取消"));
            cv.Text(s, cancelRect_.x + (cancelRect_.width - cv.Measure(s, f).x) / 2,
                    cancelRect_.y + (cancelRect_.height - cv.Measure(s, f).y) / 2, f, Col(t.text_primary));
        }
        // 确定（强调色）
        cv.Round(okRect_, S(design_metrics::kRadius8), Col(s_fontSel.empty() ? t.track_bg : t.accent));
        {
            const widgets::Font fb = draw::FontPx(design_metrics::kFontControl, true);
            const std::wstring s = U8(Tr("dlg.ok", "确定"));
            cv.Text(s, okRect_.x + (okRect_.width - cv.Measure(s, fb).x) / 2,
                    okRect_.y + (okRect_.height - cv.Measure(s, fb).y) / 2, fb,
                    s_fontSel.empty() ? Col(t.text_secondary) : draw::OnAccent(t));
        }
    }

    void UpdateSinkCaret()
    {
        const std::wstring val = sink_.Value();
        const long caret = std::clamp<long>(sink_.InsertionPoint(), 0, static_cast<long>(val.size()));
        const std::wstring key = val + L"\n" + draw::Format(L"%ld", caret) +
                                 draw::Format(L"\n%d,%d,%d,%d", searchRect_.x, searchRect_.y,
                                              searchRect_.width, searchRect_.height);
        sink_.Style(FieldBg(), FieldBg(), draw::FontPx(design_metrics::kFontControl));
        if (key == sinkCaretKey_) return;   // 光标闪烁不改位置：避免每次都离屏重绘量宽度
        sinkCaretKey_ = key;
        const widgets::Size sz = client_size();
        if (sz.x <= 0) return;
        const widgets::Font f = draw::FontPx(design_metrics::kFontControl);
        SDL_Surface* scratch = SDL_CreateSurface(1, 1, SDL_PIXELFORMAT_RGBA32);
        widgets::Canvas wc(scratch, 1.0);
        draw::Canvas cv(wc);
        const int prefix = cv.Measure(val.substr(0, static_cast<size_t>(caret)), f).x;
        const int pad = S(12);
        int x = searchRect_.x + pad + prefix;
        x = std::clamp(x, searchRect_.x + pad, searchRect_.x + searchRect_.width - S(8));
        const int h = std::max(S(16), cv.Measure(L"X", f).y);
        const int y = searchRect_.y + (searchRect_.height - h) / 2;
        if (scratch) SDL_DestroySurface(scratch);
        sink_.ShowAt(widgets::Rect(x - 1, y, 1, h));
    }

    void DrawSearchCaret(draw::Canvas& cv, const theme::ThemeTokens& t)
    {
        const bool focused = sink_.IsFocused();
        caret_.SetActive(focused);
        const std::wstring val = sink_.Value();
        const long caret = std::clamp<long>(sink_.InsertionPoint(), 0, static_cast<long>(val.size()));
        const std::wstring key = val + L"\n" + draw::Format(L"%ld", caret);
        if (key != caretKey_) {
            caretKey_ = key;
            caret_.Kick();
        }
        const std::wstring preedit = sink_.Preedit();
        const bool composing = !preedit.empty();
        if (!focused || (!caret_.Visible() && !composing)) return;

        const widgets::Font f = draw::FontPx(design_metrics::kFontControl);
        const int pad = S(12);
        const int prefix = cv.Measure(val.substr(0, static_cast<size_t>(caret)), f).x;
        int x = searchRect_.x + pad + prefix;
        x = std::clamp(x, searchRect_.x + pad, searchRect_.x + searchRect_.width - S(8));
        const int h = std::max(S(16), cv.Measure(L"X", f).y);
        const int y = searchRect_.y + (searchRect_.height - h) / 2;
        if (composing) {
            // 组字串：下划线标识未提交，插入符顺延到组字光标之后。
            draw::DrawPreedit(cv.canvas(), x, y, preedit, f, Col(t.text_primary), Col(t.accent));
            x += draw::PreeditCaretOffset(cv.canvas(), preedit, sink_.PreeditCaret(), f);
        }
        cv.Line(x, y, x, y + h, Col(t.text_primary), 1.6);
    }

    // 状态
    std::vector<int> filtered_;
    int top_ = 0;
    int selPos_ = -1;
    int hoverRow_ = -1;
    bool doneHot_ = false;
    widgets::Rect searchRect_, listRect_, previewRect_, checkRect_, okRect_, cancelRect_;
    int footerH_ = 0;
    draw::TextSink sink_;
    draw::CaretBlink caret_;
    std::wstring caretKey_;
    std::wstring sinkCaretKey_;
};

FontPickerPanel* g_fontPanel = nullptr;

} // namespace

namespace {
void close_font_dialog_now()
{
    widgets::Widget* w = g_fontDlg;
    g_fontDlg = nullptr;
    g_fontPanel = nullptr;
    if (w) delete w;
}
} // namespace

// ---------------------------------------------------------------------------
// 公开入口
// ---------------------------------------------------------------------------
namespace {

void open_font_dialog(FontPickerTarget target)
{
    if (g_fontDlg) {
        g_fontDlg->show(true);
        if (g_fontDlg->sdl_window()) SDL_RaiseWindow(g_fontDlg->sdl_window());
        g_fontDlg->invalidate();
        return;
    }

    std::vector<std::string> faces = plat::list_font_families();
    s_fontFaces.clear();
    for (const std::string& f : faces) s_fontFaces.push_back(U8(f));
    s_fontQuery.clear();

    // 初选：正文 = 当前正文字体族（缺则默认族）；界面 = 当前 UI 字体设置（缺则平台默认）。
    std::vector<std::string> wants;
    if (target == FontPickerTarget::Ui) {
        if (!g_cfg.ui_font_family.empty()) wants.push_back(g_cfg.ui_font_family);
        const std::string def = plat::ui_font_default();
        if (!def.empty()) wants.push_back(def);
    } else {
        wants.push_back(g_cfg.font_name);
        wants.push_back(g_cfg.default_font_name);
    }
    s_fontSel.clear();
    for (const std::string& want : wants) {
        if (want.empty()) continue;
        bool hit = false;
        for (const std::string& f : faces) {
            if (f == want) { s_fontSel = f; hit = true; break; }
        }
        if (hit) break;
    }

    auto* dlg = new FontPickerPanel(nullptr, target);
    g_fontDlg = dlg;
    g_fontPanel = dlg;
    dlg->set_title(target == FontPickerTarget::Ui ? Tr("dlg.font.ui_title", "选择界面字体")
                                                  : Tr("dlg.font.title", "选择字体"));
    draw::ApplyAppIcon(dlg);
    const int w = 520, h = 640;
    widgets::Rect bounds;
    if (widgets::display_usable_bounds_dip(SDL_GetPrimaryDisplay(), &bounds)) {
        dlg->set_rect(widgets::Rect(bounds.x + (bounds.w - w) / 2, bounds.y + (bounds.h - h) / 2, w, h));
    } else {
        dlg->set_rect(widgets::Rect(0, 0, w, h));
    }
    dlg->show(true);
    if (dlg->sdl_window()) SDL_RaiseWindow(dlg->sdl_window());
    dlg->FocusSearch();
}

} // namespace

void show_font_dialog() { open_font_dialog(FontPickerTarget::Body); }

void show_ui_font_dialog() { open_font_dialog(FontPickerTarget::Ui); }

bool dump_font_page_png(const std::string& path_utf8, const std::string& query)
{
    show_font_dialog();
    if (!g_fontPanel) return false;
    const widgets::Size sz = g_fontPanel->client_size_hint();
    if (sz.x <= 0 || sz.y <= 0) return false;
    // 离屏：位图按设备像素分配，用同一份 RenderTo 画上去，再落 PNG。
    const double scale = plat::ui_scale_factor();
    const int pw = static_cast<int>(std::ceil(sz.x * scale));
    const int ph = static_cast<int>(std::ceil(sz.y * scale));
    SDL_Surface* surf = SDL_CreateSurface(pw, ph, SDL_PIXELFORMAT_RGBA32);
    if (!surf) return false;
    widgets::Canvas wc(surf, scale);
    draw::Canvas cv(wc);
    g_fontPanel->RenderForDump(cv, query);
    wc.present(surf);
    widgets::Image img(pw, ph);
    bool ok = img.ok() && SDL_ConvertPixels(pw, ph, surf->format, surf->pixels, surf->pitch,
                                           SDL_PIXELFORMAT_RGB24, img.data(), pw * 3);
    if (ok) ok = img.save_png(path_utf8);
    SDL_DestroySurface(surf);
    return ok;
}

} // namespace ui_portable
