// FontPicker.cpp —— 字体选择：全自绘界面（无 HTML / litehtml）。
//
// 搜索框 + 字体列表 + 实时预览 + 覆盖开关 + 确定/取消，全部由 UiKit 绘制；
// 搜索输入经 1px 原生编辑承接器支持输入法。字体枚举仍走 wx 中性 API
// （MSW EnumFontFamilies / GTK fontconfig），两平台同源。
#include "HostInternal.h"
#include "UiKit.h"
#include "SettingsWindow.h"
#include "../Platform/Platform.h"   // plat::ui_scale_factor：离屏导出按设备像素分配位图

#include <wx/app.h>
#include <wx/dcclient.h>
#include <wx/dcscreen.h>
#include <wx/dialog.h>
#include <wx/dcmemory.h>
#include <wx/fontenum.h>
#include <wx/image.h>
#include <wx/sizer.h>

#include <algorithm>
#include <cmath>   // std::ceil：导出的设备像素尺寸
#include <cstdlib>
#include <set>
#include <string>
#include <vector>

#include "../Core/Lang.h"
#include "../Core/Theme.h"
#include "DesignMetrics.h"

namespace ui_portable {

namespace {

using uikit::U8;
using uikit::ToU8;
using uikit::Col;

std::string Tr(const char* key, const char* def)
{
    return std::string(lang::tr_or(key, def));
}

wxColour OnAccent(const theme::ThemeTokens& t)
{
    const double lum = (0.2126 * t.accent.r + 0.7152 * t.accent.g + 0.0722 * t.accent.b) / 255.0;
    return lum > 0.62 ? Col(t.text_primary) : wxColour(255, 255, 255);
}

wxDialog* g_fontDlg = nullptr;
wxArrayString s_fontFaces;
std::string s_fontQuery;
std::string s_fontSel;

class FontPickerPanel : public wxPanel {
public:
    explicit FontPickerPanel(wxWindow* parent)
        : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxWANTS_CHARS)
        , caret_([this] { Refresh(false); })
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        sink_.Bind(this);
        sink_.on_change = [this] { OnQueryChanged(); };
        sink_.on_key = [this](wxKeyEvent& e) { return OnSinkKey(e); };
        override_ = g_cfg.body_font_family_override;

        Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
            // 顶层已有 Skia 后备缓冲；用 PaintDC 按脏矩形裁剪绘制即可。若用
            // AutoBufferedPaintDC，光标每 530ms 闪烁都会整窗离屏重绘再整窗贴回，
            // 字体选择窗空闲时也会持续占用 CPU 并卡住输入。
            wxPaintDC dc(this);
            RenderTo(dc);
        });
        Bind(wxEVT_SIZE, [this](wxSizeEvent& e) { e.Skip(); LayoutForSize(); Refresh(false); });
        Bind(wxEVT_MOTION, &FontPickerPanel::OnMotion, this);
        Bind(wxEVT_LEFT_UP, &FontPickerPanel::OnLeftUp, this);
        Bind(wxEVT_MOUSEWHEEL, &FontPickerPanel::OnWheel, this);
        Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent&) { hoverRow_ = -1; Refresh(false); });
        Refilter();
    }

    void FocusSearch()
    {
        // 前景=背景：承接器只保留 1px 的字符切片，自身字形与系统 caret 一并隐藏，
        // 编辑位置由面板自绘光标表达（高 DPI 下系统 caret 会被裁、深色主题下不可见）。
        sink_.Style(FieldBg(), FieldBg(), uikit::FontPx(design_metrics::kFontControl));
        sink_.SetInsertion(static_cast<long>(sink_.Value().length()));
        Refresh(false);
        UpdateSinkCaret();
        sink_.Focus();
    }

    void SetQuery(const std::string& q)
    {
        sink_.SetValue(U8(q));
        OnQueryChanged();
    }

    void RenderForDump(wxDC& dc, const std::string& query)
    {
        if (query != "@live") SetQuery(query);   // @live：保留输入框现值（IME 采帧用）
        LayoutForSize();
        hoverRow_ = -1;
        RenderTo(dc);
    }

private:
    int S(int v) const { return static_cast<int>(v * (GetDPI().y > 0 ? GetDPI().y / 96.0 : 1.0) + 0.5); }

    bool override_ = false;

    wxColour FieldBg() const { return Col(theme::current().window_bg); }

    void LayoutForSize()
    {
        const wxSize sz = GetClientSize();
        const int m = S(24);
        searchRect_ = wxRect(m, S(76), std::max(S(100), sz.x - m * 2), S(38));
        footerH_ = S(76);
        previewRect_ = wxRect(m, sz.y - footerH_ - S(106), std::max(0, sz.x - m * 2), S(92));
        listRect_ = wxRect(m, S(130), std::max(0, sz.x - m * 2),
                           std::max(S(40), previewRect_.y - S(18) - S(130)));
        checkRect_ = wxRect(m, sz.y - footerH_ + S(8), S(20), S(20));
        okRect_ = wxRect(sz.x - m - S(92), sz.y - footerH_ + S(4), S(92), S(38));
        cancelRect_ = wxRect(okRect_.x - S(12) - S(92), okRect_.y, S(92), S(38));
        top_ = std::clamp(top_, 0, MaxTop());
    }

    int RowH() const { return S(42); }
    int VisRows() const { return std::max(1, listRect_.height / RowH()); }
    int MaxTop() const { return std::max(0, static_cast<int>(filtered_.size()) - VisRows()); }

    void Refilter()
    {
        const wxString q = U8(s_fontQuery).Lower();
        filtered_.clear();
        for (std::size_t i = 0; i < s_fontFaces.size(); ++i) {
            if (!q.empty() && !s_fontFaces[i].Lower().Contains(q)) continue;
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
        Refresh(false);
    }

    bool OnSinkKey(wxKeyEvent& e)
    {
        const int key = e.GetKeyCode();
        if (key == WXK_UP || key == WXK_DOWN) {
            MoveSelection(key == WXK_UP ? -1 : 1);
            return true;
        }
        if (key == WXK_RETURN || key == WXK_NUMPAD_ENTER) { Apply(); return true; }
        if (key == WXK_ESCAPE) { Cancel(); return true; }
        if (key == WXK_TAB) return true;   // 唯一输入位：吞掉 Tab，避免焦点逃逸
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
        Refresh(false);
    }

    void OnMotion(wxMouseEvent& e)
    {
        const wxPoint p = e.GetPosition();
        int row = -1;
        if (listRect_.Contains(p)) {
            const int idx = top_ + (p.y - listRect_.y) / RowH();
            if (idx >= 0 && idx < static_cast<int>(filtered_.size())) row = idx;
        }
        if (row != hoverRow_) { hoverRow_ = row; Refresh(false); }

        const bool hotDone = doneRectHot(p);
        if (hotDone != doneHot_) { doneHot_ = hotDone; Refresh(false); }
        e.Skip();
    }

    bool doneRectHot(const wxPoint& p) const
    {
        return okRect_.Contains(p) || cancelRect_.Contains(p) || checkRect_.Contains(p);
    }

    void OnWheel(wxMouseEvent& e)
    {
        if (listRect_.Contains(e.GetPosition())) {
            const int delta = e.GetWheelRotation();
            const int unit = std::max(1, e.GetWheelDelta());
            const int step = (delta > 0 ? -1 : 1) * std::max(1, std::abs(delta / unit));
            top_ = std::clamp(top_ + step, 0, MaxTop());
            Refresh(false);
        }
    }

    void OnLeftUp(wxMouseEvent& e)
    {
        const wxPoint p = e.GetPosition();
        if (okRect_.Contains(p)) { Apply(); return; }
        if (cancelRect_.Contains(p)) { Cancel(); return; }
        if (checkRect_.Contains(p)) {
            override_ = !override_;
            FocusSearch();
            Refresh(false);
            return;
        }
        if (searchRect_.Contains(p)) {
            const wxFont f = uikit::FontPx(design_metrics::kFontControl);
            wxClientDC dc(this);
            uikit::Canvas cv(dc);
            const wxString val = sink_.Value();
            const int x = p.x - searchRect_.x - S(12);
            long best = 0;
            int bestD = 1 << 30;
            for (long i = 0; i <= static_cast<long>(val.length()); ++i) {
                const int d = std::abs(cv.Measure(val.Left(static_cast<size_t>(i)), f).x - x);
                if (d < bestD) { bestD = d; best = i; }
            }
            sink_.SetInsertion(best);
            FocusSearch();
            return;
        }
        if (listRect_.Contains(p)) {
            const int idx = top_ + (p.y - listRect_.y) / RowH();
            if (idx >= 0 && idx < static_cast<int>(filtered_.size())) {
                selPos_ = idx;
                s_fontSel = ToU8(s_fontFaces[static_cast<size_t>(filtered_[static_cast<size_t>(idx)])]);
                FocusSearch();   // 搜索框保持输入焦点，点击列表不打断连续过滤
                Refresh(false);
            }
        }
    }

    void Apply()
    {
        if (s_fontSel.empty()) return;
        g_cfg.font_name = s_fontSel;
        g_cfg.body_font_family_override = override_;
        g_cfg.save_global();
        render_current_chapter();
        Cancel();
    }

    void Cancel()
    {
        if (g_fontDlg) g_fontDlg->Close();
    }

    void RenderTo(wxDC& dc)
    {
        LayoutForSize();
        const wxSize sz = GetClientSize();
        const theme::ThemeTokens& t = theme::current();
        uikit::Canvas cv(dc);
        dc.SetBackground(wxBrush(Col(t.window_bg)));
        dc.Clear();

        // 标题与统计
        // Q-42（Gemini 定）：标题 20 px 加粗（原来 uikit::FontPxExact(design_metrics::legacy::kFont16,true) 是 16pt ≈ 21px，
        // 但磅值与 DPI 绑死；改成像素字号 20，与预览同一口径）。
        {
            wxFont titleFont = uikit::FontPx(design_metrics::kFontSection, true);   // 字号由下面的 SetPixelSize 覆盖
            titleFont.SetPixelSize(wxSize(0, std::max(12, S(20))));
            titleFont.MakeBold();
            cv.Text(U8(Tr("dlg.font.caption", "字体")), S(24), S(20), titleFont,
                    Col(t.text_primary));
        }
        const wxString count = wxString::Format(wxT("%d / %d "),
                                                static_cast<int>(filtered_.size()),
                                                static_cast<int>(s_fontFaces.size())) +
                               U8(Tr("dlg.font.available", "可用字体"));
        const wxFont fSmall = uikit::FontPxExact(design_metrics::legacy::kFont9_5);
        cv.Text(count, sz.x - S(24) - cv.Measure(count, fSmall).x, S(28),
                fSmall, Col(t.text_secondary));

        DrawSearch(cv, t);
        DrawSearchCaret(cv, t);
        DrawList(cv, t);
        DrawPreview(cv, t);
        DrawFooter(cv, t);
        UpdateSinkCaret();
    }

    void DrawSearch(uikit::Canvas& cv, const theme::ThemeTokens& t)
    {
        cv.Round(searchRect_, S(design_metrics::legacy::kRadius9), FieldBg());
        cv.RoundStroke(searchRect_, S(design_metrics::legacy::kRadius9), Col(t.accent), 1.6);
        const wxString val = sink_.Value();
        const wxFont f = uikit::FontPx(design_metrics::kFontControl);
        const int pad = S(12);
        const int ty = searchRect_.y + (searchRect_.height - cv.Measure(wxT("X"), f).y) / 2;
        if (val.empty()) {
            cv.Text(U8(Tr("dlg.font.search", "搜索字体…")), searchRect_.x + pad, ty,
                    f, Col(t.text_secondary));
        } else {
            const long a = sink_.SelFrom(), b = sink_.SelTo();
            if (a != b) {
                const int sx = searchRect_.x + pad + cv.Measure(val.Left(std::min<long>(a, b)), f).x;
                const int ex = searchRect_.x + pad + cv.Measure(val.Left(std::max<long>(a, b)), f).x;
                cv.Round(wxRect(sx, searchRect_.y + S(6), std::max(1, ex - sx),
                                searchRect_.height - S(12)), S(design_metrics::kRadius3), Col(t.accent_soft));
            }
            cv.Text(uikit::Ellipsize(cv.dc(), val, searchRect_.width - pad * 2),
                    searchRect_.x + pad, ty, f, Col(t.text_primary));
        }
    }

    void DrawList(uikit::Canvas& cv, const theme::ThemeTokens& t)
    {
        const wxFont f = uikit::FontPx(design_metrics::kFontControl);
        const wxFont fSel = uikit::FontPx(design_metrics::kFontControl, true);
        if (filtered_.empty()) {
            const wxString msg = U8(Tr("dlg.font.no_match", "没有匹配的字体"));
            const wxSize ext = cv.Measure(msg, f);
            cv.Text(msg, listRect_.x + std::max(0, (listRect_.width - ext.x) / 2),
                    listRect_.y + std::max(S(8), (listRect_.height - ext.y) / 2),
                    f, Col(t.text_secondary));
            return;
        }

        dc_clip_helper(cv);
        for (int i = top_; i < static_cast<int>(filtered_.size()); ++i) {
            const int y = listRect_.y + (i - top_) * RowH();
            if (y >= listRect_.GetBottom()) break;
            const wxRect row(listRect_.x, y, listRect_.width, RowH());
            const bool sel = i == selPos_;
            const bool hot = !sel && i == hoverRow_;
            if (sel) {
                cv.Round(wxRect(row.x, row.y + S(2), row.width, row.height - S(4)), S(design_metrics::kRadius8), Col(t.accent_soft));
                cv.Round(wxRect(row.x + S(4), row.y + S(10), S(3), row.height - S(20)), S(design_metrics::legacy::kRadius1_5), Col(t.accent));
            } else if (hot) {
                cv.Round(wxRect(row.x, row.y + S(2), row.width, row.height - S(4)), S(design_metrics::kRadius8), Col(t.hover_bg));
            }
            const wxString name = s_fontFaces[static_cast<size_t>(filtered_[static_cast<size_t>(i)])];
            cv.Text(uikit::Ellipsize(cv.dc(), name, row.width - S(40)),
                    row.x + S(22), row.y + (row.height - cv.Measure(name, f).y) / 2,
                    sel ? fSel : f, Col(sel ? t.text_primary : t.text_secondary));
        }
        cv.dc().DestroyClippingRegion();

        // 细滚动条
        if (MaxTop() > 0) {
            const int x = listRect_.GetRight() + S(4);
            const int h = listRect_.height;
            const int thumbH = std::max(S(30), h * VisRows() / std::max(1, static_cast<int>(filtered_.size())));
            const int span = std::max(1, h - thumbH);
            const int ty = listRect_.y + span * top_ / std::max(1, MaxTop());
            cv.Round(wxRect(x, listRect_.y, S(5), h), S(design_metrics::legacy::kRadius2_5), Col(t.track_bg));
            cv.Round(wxRect(x, ty, S(5), thumbH), S(design_metrics::legacy::kRadius2_5), Col(t.border));
        }
    }

    void dc_clip_helper(uikit::Canvas& cv)
    {
        cv.dc().SetClippingRegion(listRect_);
    }

    void DrawPreview(uikit::Canvas& cv, const theme::ThemeTokens& t)
    {
        cv.Round(previewRect_, S(design_metrics::kRadius12), Col(t.status_bg));
        cv.RoundStroke(previewRect_, S(design_metrics::kRadius12), Col(t.border), 1.0);

        const wxString sample = U8(Tr("dlg.font.preview_text",
            "The quick brown fox jumps over the lazy dog. 0123456789 汉字预览"));
        // Q-42：预览样字 20 px（与标题同尺）。wxFontInfo 在本仓 shim 里只有 FaceName，
        // 像素字号走 wxFont::SetPixelSize（SdlCompat sr_base.h:809）。
        const int previewPx = std::max(12, S(20));
        wxFont f = uikit::FontPx(design_metrics::kFontSection);   // 字号由下面的 SetPixelSize 覆盖
        f.SetPixelSize(wxSize(0, previewPx));
        if (!s_fontSel.empty()) {
            const wxString face = U8(s_fontSel);
            if (face.length() > 0) {
                wxFontInfo fi(15);
                fi.FaceName(face);
                f = wxFont(fi);
                f.SetPixelSize(wxSize(0, previewPx));
            }
        }
        const int pad = S(18);
        const int ty = previewRect_.y + S(16);
        cv.Text(uikit::Ellipsize(cv.dc(), sample, previewRect_.width - pad * 2),
                previewRect_.x + pad, ty, f, Col(t.text_primary));
        const wxFont fName = uikit::FontPxExact(design_metrics::legacy::kFont9_5);
        const wxString name = s_fontSel.empty()
            ? U8(Tr("dlg.font.none_selected", "未选择字体"))
            : U8(s_fontSel);
        cv.Text(uikit::Ellipsize(cv.dc(), name, previewRect_.width - pad * 2),
                previewRect_.x + pad, previewRect_.y + previewRect_.height - S(30),
                fName, Col(t.text_secondary));
    }

    void DrawFooter(uikit::Canvas& cv, const theme::ThemeTokens& t)
    {
        const wxFont f = uikit::FontPx(design_metrics::kFontControl);
        if (override_) {
            cv.Round(checkRect_, S(design_metrics::kRadius6), Col(t.accent));
            cv.Checkmark(checkRect_.x, checkRect_.y, checkRect_.width, checkRect_.height,
                         OnAccent(t), S(2));
        } else {
            cv.Round(checkRect_, S(design_metrics::kRadius6), Col(t.window_bg));
            cv.RoundStroke(checkRect_, S(design_metrics::kRadius6), Col(t.border_control), 1.2);
        }
        const wxString label = U8(Tr("dlg.prefs.override_font",
            "覆盖书内字体族（强制使用所选系统字体）"));
        cv.Text(uikit::Ellipsize(cv.dc(), label, cancelRect_.x - checkRect_.GetRight() - S(24)),
                checkRect_.GetRight() + S(10),
                checkRect_.y + (checkRect_.height - cv.Measure(label, f).y) / 2, f,
                Col(t.text_primary));

        // 取消（描边）
        cv.Round(cancelRect_, S(design_metrics::legacy::kRadius9), Col(t.window_bg));
        cv.RoundStroke(cancelRect_, S(design_metrics::legacy::kRadius9),
                       Col(doneHot_ ? t.accent : t.border_control), doneHot_ ? 1.5 : 1.1);
        {
            const wxString s = U8(Tr("dlg.cancel", "取消"));
            cv.Text(s, cancelRect_.x + (cancelRect_.width - cv.Measure(s, f).x) / 2,
                    cancelRect_.y + (cancelRect_.height - cv.Measure(s, f).y) / 2,
                    f, Col(t.text_primary));
        }
        // 确定（强调色）
        cv.Round(okRect_, S(design_metrics::legacy::kRadius9), Col(s_fontSel.empty() ? t.track_bg : t.accent));
        {
            const wxFont fb = uikit::FontPx(design_metrics::kFontControl, true);
            const wxString s = U8(Tr("dlg.ok", "确定"));
            cv.Text(s, okRect_.x + (okRect_.width - cv.Measure(s, fb).x) / 2,
                    okRect_.y + (okRect_.height - cv.Measure(s, fb).y) / 2,
                    fb, s_fontSel.empty() ? Col(t.text_secondary) : OnAccent(t));
        }
    }

    void UpdateSinkCaret()
    {
        const wxString val = sink_.Value();
        const long caret = std::clamp<long>(sink_.InsertionPoint(), 0, val.length());
        const wxString key = val + wxT("\n") + wxString::Format(wxT("%ld"), caret) +
                             wxString::Format(wxT("\n%d,%d,%d,%d"), searchRect_.x, searchRect_.y,
                                              searchRect_.width, searchRect_.height);
        sink_.Style(FieldBg(), FieldBg(), uikit::FontPx(design_metrics::kFontControl));
        if (key == sinkCaretKey_) return; // 光标闪烁不改位置：避免每次都离屏重绘量宽度
        sinkCaretKey_ = key;
        const wxSize sz = GetClientSize();
        if (sz.x <= 0) return;
        const wxFont f = uikit::FontPx(design_metrics::kFontControl);
        wxScreenDC dc; // 仅用 GetTextExtent 量宽度，避免 ClientDC 触发整窗离屏渲染
        uikit::Canvas cv(dc);
        const int prefix = cv.Measure(val.Left(static_cast<size_t>(caret)), f).x;
        const int pad = S(12);
        int x = searchRect_.x + pad + prefix;
        x = std::clamp(x, searchRect_.x + pad, searchRect_.GetRight() - S(8));
        const int h = std::max(S(16), cv.Measure(wxT("X"), f).y);
        const int y = searchRect_.y + (searchRect_.height - h) / 2;
        sink_.ShowAt(wxRect(x - 1, y, 1, h));
    }

    void DrawSearchCaret(uikit::Canvas& cv, const theme::ThemeTokens& t)
    {
        const bool focused = sink_.IsFocused();
        caret_.SetActive(focused);
        const wxString val = sink_.Value();
        const long caret = std::clamp<long>(sink_.InsertionPoint(), 0, static_cast<long>(val.length()));
        const wxString key = val + wxT("\n") + wxString::Format(wxT("%ld"), caret);
        if (key != caretKey_) {
            caretKey_ = key;
            caret_.Kick();
        }
        const wxString preedit = sink_.Preedit();
        const bool composing = !preedit.empty();
        if (!focused || (!caret_.Visible() && !composing)) return;

        const wxFont f = uikit::FontPx(design_metrics::kFontControl);
        const int pad = S(12);
        const int prefix = cv.Measure(val.Left(static_cast<size_t>(caret)), f).x;
        int x = searchRect_.x + pad + prefix;
        x = std::clamp(x, searchRect_.x + pad, searchRect_.GetRight() - S(8));
        const int h = std::max(S(16), cv.Measure(wxT("X"), f).y);
        const int y = searchRect_.y + (searchRect_.height - h) / 2;
        if (composing) {
            // 组字串：下划线标识未提交，插入符顺延到组字光标之后。
            uikit::DrawPreedit(cv, x, y, preedit, f, Col(t.text_primary), Col(t.accent));
            x += uikit::PreeditCaretOffset(cv, preedit, sink_.PreeditCaret(), f);
        }
        cv.Line(x, y, x, y + h, Col(t.text_primary), 1.6);
    }

    // 状态
    std::vector<int> filtered_;
    int top_ = 0;
    int selPos_ = -1;
    int hoverRow_ = -1;
    bool doneHot_ = false;
    wxRect searchRect_, listRect_, previewRect_, checkRect_, okRect_, cancelRect_;
    int footerH_ = 0;
    uikit::TextSink sink_;
    uikit::CaretBlink caret_;
    wxString caretKey_;
    wxString sinkCaretKey_;
};

FontPickerPanel* g_fontPanel = nullptr;

} // namespace

// ---------------------------------------------------------------------------
// 公开入口
// ---------------------------------------------------------------------------
void show_font_dialog()
{
    if (g_fontDlg) { g_fontDlg->Raise(); return; }

    wxFontEnumerator enumerator;
    wxArrayString faces = enumerator.GetFacenames();
    {
        std::set<wxString> uniq(faces.begin(), faces.end());
        faces.assign(uniq.begin(), uniq.end());
        faces.Sort();
    }
    s_fontFaces = faces;
    s_fontQuery.clear();

    s_fontSel.clear();
    for (const char* want : { g_cfg.font_name.c_str(), g_cfg.default_font_name.c_str() }) {
        if (!want || !*want) continue;
        const int k = s_fontFaces.Index(wxString::FromUTF8(want), false);
        if (k != wxNOT_FOUND) { s_fontSel = std::string(s_fontFaces[k].utf8_str()); break; }
    }

    g_fontDlg = new wxDialog(parent_frame(), wxID_ANY,
        U8(Tr("dlg.font.caption", "字体")), wxDefaultPosition, wxDefaultSize,
        wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER);
    uikit::ApplyAppIcon(g_fontDlg);
    g_fontDlg->SetSize(g_fontDlg->FromDIP(wxSize(520, 640)));
    auto* panel = new FontPickerPanel(g_fontDlg);
    g_fontPanel = panel;
    auto* root = new wxBoxSizer(wxVERTICAL);
    root->Add(panel, 1, wxEXPAND);
    g_fontDlg->SetSizer(root);
    g_fontDlg->Layout();

    g_fontDlg->Bind(wxEVT_CLOSE_WINDOW, [](wxCloseEvent& e) {
        g_fontDlg = nullptr;
        g_fontPanel = nullptr;
        e.Skip();
    });
    g_fontDlg->Centre();
    g_fontDlg->Show();
    panel->FocusSearch();
}

bool dump_font_page_png(const std::string& path_utf8, const std::string& query)
{
    show_font_dialog();
    if (!g_fontPanel) return false;
    g_fontPanel->GetParent()->Layout();
    const wxSize sz = g_fontPanel->GetClientSize();
    if (sz.x <= 0 || sz.y <= 0) return false;
    // 位图按设备像素分配 + DC 同倍率绘制（同 SettingsWindow::render_page_png 的口径）。
    // 24 位：GDI 文本绘制不写 alpha，32 位位图存 PNG 后文字/图形会被透明通道吞掉。
    const double scale = plat::ui_scale_factor();
    wxBitmap bmp(static_cast<int>(std::ceil(sz.x * scale)),
                 static_cast<int>(std::ceil(sz.y * scale)), 24);
    {
        wxMemoryDC mdc(bmp);
        mdc.SetContentScale(scale);
        g_fontPanel->RenderForDump(mdc, query);
    }
    wxImage img = bmp.ConvertToImage();
    return img.IsOk() && img.SaveFile(U8(path_utf8), wxBITMAP_TYPE_PNG);
}

} // namespace ui_portable
