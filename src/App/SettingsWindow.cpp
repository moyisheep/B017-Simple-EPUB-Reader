// SettingsWindow.cpp —— 偏好设置：全自绘界面（无 HTML / litehtml）。
//
// 版式：左侧固定导航 + 右侧标题栏与滚动内容卡片；控件（复选/单选/输入框/
// 循环选择/链接）全部由 UiKit 直接绘制。文本输入叠放 1px 原生编辑承接器
// （TextSink）以支持输入法，显示仍由本窗口绘制。所有取值与落盘仍走既有
// ui_portable::on_settings_* 通道，语义与旧 HTML 设置页一致。
#include "SettingsWindow.h"

#include <wx/app.h>
#include <wx/frame.h>
#include <wx/sizer.h>
#include <wx/timer.h>
#include <wx/filedlg.h>
#include <wx/dirdlg.h>
#include <wx/dcmemory.h>
#include <wx/dcbuffer.h>
#include <wx/dcscreen.h>
#include <wx/image.h>

#include <algorithm>
#include <cmath>   // std::ceil：导出的设备像素尺寸
#include <cstdio>
#include <functional>
#include <cstdlib>
#include <string>
#include <vector>

#include "AccelDefs.h"
#include "Commands.h"        // 语言切换命令 + extern g_cfg
#include "ThemeManager.h"
#include "UiKit.h"
#include "WxPortableHost.h"
#include "../Core/Lang.h"
#include "../Core/Theme.h"
#include "../Platform/Platform.h"
#include "DesignMetrics.h"

namespace settings_win {

namespace {

using uikit::U8;
using uikit::ToU8;
using uikit::Col;

constexpr int  kPages = 6;
constexpr int  kApplyDelayMs = 150;

std::string Tr(const char* key, const char* fallback)
{
    return std::string(lang::tr_or(key, fallback));
}

wxColour OnAccent(const theme::ThemeTokens& t)
{
    const double lum = (0.2126 * t.accent.r + 0.7152 * t.accent.g + 0.0722 * t.accent.b) / 255.0;
    return lum > 0.62 ? Col(t.text_primary) : wxColour(255, 255, 255);
}

// 行尾避头标点：中文句读/闭括号不单独落到下一行行首。
bool IsClosingPunct(wxUniChar ch)
{
    static const wchar_t kPunct[] = {
        0x3001, 0x3002, 0xFF0C, 0xFF1B, 0xFF1A, 0xFF01, 0xFF1F, 0xFF09,
        0x300B, 0x300D, 0x300F, 0x201D, 0x2019, 0x2026, 0
    };
    for (int i = 0; kPunct[i]; ++i)
        if (ch == kPunct[i]) return true;
    return false;
}

// 按像素宽度折行：拉丁词按空格断行，CJK 可逐字断行；不依赖布局器。
std::vector<wxString> WrapText(uikit::Canvas& cv, const wxString& text,
                               const wxFont& f, int maxW)
{
    std::vector<wxString> lines;
    if (text.empty()) return lines;
    if (maxW <= 0) { lines.push_back(text); return lines; }

    // 分词：连续 ASCII 非空白字符为一个词；空白单独成词；CJK 逐字，
    // 闭标点并入前一词（避免行首孤立标点）。
    std::vector<wxString> tokens;
    for (size_t i = 0; i < text.length(); ++i) {
        const wxUniChar ch = text[i];
        if (ch == wxT('\n')) {
            tokens.push_back(wxString(wxT('\n')));
            continue;
        }
        const bool space = ch == wxT(' ') || ch == wxT('\t');
        const bool word = ch < 0x80 && !space;
        if (word) {
            wxString tok;
            while (i < text.length()) {
                const wxUniChar c = text[i];
                if (c >= 0x80 || c == wxT(' ') || c == wxT('\t') || c == wxT('\n')) break;
                tok += c;
                ++i;
            }
            --i;
            tokens.push_back(tok);
        } else if (space) {
            wxString tok;
            while (i < text.length()) {
                const wxUniChar c = text[i];
                if (c != wxT(' ') && c != wxT('\t')) break;
                tok += c;
                ++i;
            }
            --i;
            tokens.push_back(tok);
        } else {
            const wxString one(ch);
            if (IsClosingPunct(ch) && !tokens.empty() &&
                tokens.back() != wxT("\n") &&
                !(tokens.back().length() > 0 && (tokens.back()[0] == wxT(' ') || tokens.back()[0] == wxT('\t')))) {
                tokens.back() += one;
            } else {
                tokens.push_back(one);
            }
        }
    }

    wxString line;
    auto trimRight = [](wxString& v) {
        while (!v.empty() && (v.Last() == wxT(' ') || v.Last() == wxT('\t')))
            v.RemoveLast();
    };
    for (const wxString& tok : tokens) {
        if (tok == wxT("\n")) {
            trimRight(line);
            lines.push_back(line);
            line.clear();
            continue;
        }
        const bool isSpace = tok.length() > 0 && (tok[0] == wxT(' ') || tok[0] == wxT('\t'));
        if (isSpace) {
            if (!line.empty()) line += tok;
            continue;
        }
        const wxString cand = line + tok;
        if (!line.empty() && cv.Measure(cand, f).x > maxW) {
            trimRight(line);
            if (!line.empty()) lines.push_back(line);
            line = tok;
        } else {
            line = cand;
        }
        // 超长单词兜底：按字符硬切。
        if (cv.Measure(line, f).x > maxW && line.length() > 1) {
            wxString rest = line;
            line.clear();
            for (size_t k = 0; k < rest.length(); ++k) {
                wxString nx = line;
                nx += rest[k];
                if (!line.empty() && cv.Measure(nx, f).x > maxW) {
                    lines.push_back(line);
                    line = wxString(rest[k]);
                } else {
                    line = nx;
                }
            }
        }
    }
    trimRight(line);
    if (!line.empty()) lines.push_back(line);
    if (lines.empty()) lines.push_back(text);
    return lines;
}

// 自绘下拉菜单：设置页内的轻量浮层子窗（不用原生菜单，跨平台观感一致）。
// 弹出时截获自身区域内的点击；外部点击由 SettingsPanel 关闭。
class DropMenu : public wxPanel
{
public:
    std::function<void(int)> onPick;
    std::function<void()> onCancel;

    DropMenu(wxWindow* parent, std::vector<wxString> labels, int current)
        : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE)
        , labels_(std::move(labels)), cur_(current), hover_(current)
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        SetCursor(wxCursor(wxCURSOR_ARROW));
        Bind(wxEVT_PAINT, [this](wxPaintEvent&) { Paint(); });
        Bind(wxEVT_MOTION, [this](wxMouseEvent& e) {
            const int h = Hit(e.GetPosition());
            if (h != hover_) { hover_ = h; Refresh(false); }
            e.Skip();
        });
        Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent&) { hover_ = -1; Refresh(false); });
        Bind(wxEVT_LEFT_UP, [this](wxMouseEvent& e) {
            const int h = Hit(e.GetPosition());
            if (h >= 0 && onPick) onPick(h);
        });
        Bind(wxEVT_KEY_DOWN, [this](wxKeyEvent& e) {
            const int n = Count();
            if (n <= 0) { e.Skip(); return; }
            const int key = e.GetKeyCode();
            if (key == WXK_UP || key == WXK_DOWN) {
                const int base = hover_ < 0 ? cur_ : hover_;
                const int h = ((base + (key == WXK_DOWN ? 1 : -1)) % n + n) % n;
                SetHover(h);
            } else if (key == WXK_HOME) {
                SetHover(0);
            } else if (key == WXK_END) {
                SetHover(n - 1);
            } else if (key == WXK_RETURN || key == WXK_NUMPAD_ENTER || key == WXK_SPACE) {
                Pick(hover_ >= 0 ? hover_ : cur_);
            } else if (key == WXK_ESCAPE) {
                if (onCancel) onCancel();
            } else {
                e.Skip();
            }
        });
    }

    int PadY() const { return S(6); }
    int RowH() const { return S(34); }
    int PreferredH() const { return PadY() * 2 + RowH() * static_cast<int>(labels_.size()); }
    int Count() const { return static_cast<int>(labels_.size()); }
    int Current() const { return cur_; }
    int Hover() const { return hover_; }
    void SetHover(int h)
    {
        if (h != hover_) { hover_ = h; Refresh(false); }
    }
    void Pick(int h)
    {
        if (h >= 0 && h < Count() && onPick) onPick(h);
    }

private:
    int S(int v) const { return static_cast<int>(v * (GetDPI().y > 0 ? GetDPI().y / 96.0 : 1.0) + 0.5); }
    int Hit(const wxPoint& p) const
    {
        if (p.y < PadY()) return -1;
        const int r = (p.y - PadY()) / RowH();
        return r >= 0 && r < static_cast<int>(labels_.size()) ? r : -1;
    }
public:
    // org：绘制原点（窗口自身为 0,0；取证合成到父页面时传面板内坐标）。
    void PaintTo(wxDC& dc, const wxPoint& org)
    {
        const theme::ThemeTokens& t = theme::current();
        uikit::Canvas cv(dc);
        const wxSize sz = GetClientSize();
        // 纸面卡片：圆角 + 1px 边，白底（与设置页同 token，不用大色块）。
        cv.Round(wxRect(org.x, org.y, sz.x, sz.y), S(design_metrics::legacy::kRadius9), Col(t.find_popup_bg));
        cv.RoundStroke(wxRect(org.x, org.y, sz.x, sz.y), S(design_metrics::legacy::kRadius9), Col(t.border), 1.0);
        const wxFont f = uikit::FontPxExact(design_metrics::legacy::kFont11);
        for (std::size_t i = 0; i < labels_.size(); ++i) {
            const wxRect r(org.x + S(5), org.y + PadY() + static_cast<int>(i) * RowH(),
                           sz.x - S(10), RowH() - S(2));
            const bool sel = static_cast<int>(i) == cur_;
            const bool hot = static_cast<int>(i) == hover_;
            if (sel) cv.Round(r, S(design_metrics::kRadius6), Col(t.accent_soft));
            else if (hot) cv.Round(r, S(design_metrics::kRadius6), Col(t.hover_bg));
            const wxSize ext = cv.Measure(labels_[i], f);
            cv.Text(labels_[i], r.x + S(10), r.y + (r.height - ext.y) / 2, f,
                    Col(sel ? t.text_primary : t.text_secondary));
            if (sel) {
                const int cx = r.x + r.width - S(14);
                const int cy = r.y + r.height / 2;
                cv.Circle(cx, cy, S(3), Col(t.accent));
            }
        }
    }

    void Paint()
    {
        wxAutoBufferedPaintDC dc(this);
        PaintTo(dc, wxPoint(0, 0));
    }

private:
    std::vector<wxString> labels_;
    int cur_ = 0;
    int hover_ = -1;
};

// ---------------------------------------------------------------------------
// 页面模型：一行 = 一个控件或说明；所有交互走 id。
// ---------------------------------------------------------------------------
struct Item {
    enum class Kind { Section, Check, Hint, Field, Cycle, Radio, Kv, Actions };
    Kind kind = Kind::Hint;
    std::string id;
    std::string label;
    std::string value;                  // 文本值 / 右侧说明
    bool on = false;
    bool enabled = true;
    int selected = 0;                   // Radio 选中项
    std::vector<std::pair<std::string, std::string>> opts;  // Radio / Actions
    // 布局结果（内容坐标，未含滚动）
    wxRect rect;
    wxRect ctrl;
    std::vector<wxRect> optRects;
    std::vector<wxRect> actRects;
    std::vector<wxString> lines;   // 折行后的提示文案
    bool divider = false;          // 行顶发丝线（同区块内后续控件行）
};

class SettingsPanel : public wxPanel {
public:
    SettingsPanel(wxWindow* parent, int page)
        : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxWANTS_CHARS)
        , page_(std::clamp(page, 0, kPages - 1))
        , caret_([this] { Refresh(false); })
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        sink_.Bind(this);
        sink_.on_change = [this] { OnSinkChanged(); };
        sink_.on_key = [this](wxKeyEvent& e) { return OnSinkKey(e); };
        timer_ = new wxTimer(this, wxID_ANY);
        Bind(wxEVT_TIMER, [this](wxTimerEvent&) { FlushPending(); });
        Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
            const bool tr = std::getenv("SR_PAINT_TRACE") != nullptr;
            const auto t0 = std::chrono::steady_clock::now();
            wxAutoBufferedPaintDC dc(this);
            const auto t1 = std::chrono::steady_clock::now();
            RenderTo(dc);
            if (tr) {
                const auto t2 = std::chrono::steady_clock::now();
                auto ms = [](auto a, auto b) {
                    return std::chrono::duration<double, std::milli>(b - a).count();
                };
                std::fprintf(stderr, "[set] dc=%.1f render=%.1f\n", ms(t0, t1), ms(t1, t2));
            }
        });
        Bind(wxEVT_SIZE, [this](wxSizeEvent& e) {
            e.Skip();
            CloseDrop();
            LayoutItems();
            Refresh(false);
        });
        Bind(wxEVT_MOTION, &SettingsPanel::OnMotion, this);
        Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent&) { SetHover(-1, -1); });
        Bind(wxEVT_LEFT_DOWN, &SettingsPanel::OnLeftDown, this);
        Bind(wxEVT_LEFT_UP, &SettingsPanel::OnLeftUp, this);
        Bind(wxEVT_MOUSEWHEEL, &SettingsPanel::OnWheel, this);
        Bind(wxEVT_KEY_DOWN, &SettingsPanel::OnKey, this);
        Rebuild();
    }

    int Page() const { return page_; }

    void SetPage(int page)
    {
        EndEdit(false);
        CloseDrop();
        page_ = std::clamp(page, 0, kPages - 1);
        scroll_ = 0;
        keyFocus_ = false;
        focusIdx_ = -1;
        focusAct_ = -1;
        Rebuild();
        Refresh(false);
    }

    void Rebuild()
    {
        CloseDrop();
        const std::string keepId =
            (focusIdx_ >= 0 && focusIdx_ < static_cast<int>(items_.size()))
                ? items_[static_cast<std::size_t>(focusIdx_)].id : std::string();
        const int keepIdx = focusIdx_;
        items_.clear();
        navRects_.assign(kPages, wxRect());
        BuildPage();
        LayoutItems();
        if (!keepId.empty()) focusIdx_ = FindItem(keepId);
        else focusIdx_ = keepIdx;
        if (!IsFocusable(focusIdx_)) focusIdx_ = FirstFocusable();
        SyncFocusOpt();
        Refresh(false);
    }

    // 主题重绘推迟到设置窗关闭：主题切换若逐次提交，会引发主窗口整书重排，
    // 单选项点击因此明显卡顿。设置窗自身已由 theme 订阅即时重绘。
    // 落盘也按批合并：勾选/输入只在定时器到点写一次，不再每次按键都重建
    // TOML + State.db（实测单次 11~17ms，输入框逐字符落盘会明显发涩）。
    void FlushPending(bool closeNow = false)
    {
        if (pending_) {
            pending_ = false;
            const bool themeChanged = (pendingEffect_ & ui_portable::kSetEffectTheme) != 0;
            const bool relayout = (pendingEffect_ & ui_portable::kSetEffectRelayout) != 0;
            pendingEffect_ = 0;
            g_cfg.save_global(closeNow);   // 关闭时连 State.db 一起写
            if (themeChanged && !closeNow) {
                deferredTheme_ = true;
                ui_portable::refresh_view();   // 主题整书重排仍推迟到关闭
            } else if (relayout || themeChanged) {
                ui_portable::apply_settings_pending(themeChanged);
            } else {
                ui_portable::refresh_view();
            }
        } else if (closeNow && deferredTheme_) {
            g_cfg.save_global(true);   // 早前批次只写了 TOML，关闭时补一次完整落盘
            ui_portable::apply_settings_pending(true);
        }
        if (closeNow) deferredTheme_ = false;
    }

    // 供取证导出：不交互、不折叠焦点。
    void RenderForDump(wxDC& dc, int scroll)
    {
        scroll_ = std::max(0, scroll);
        LayoutItems();
        activeId_.clear();
        hoverIdx_ = hoverOpt_ = hoverAct_ = -1;
        RenderTo(dc);
        // 下拉子窗不参与父面板绘制；取证时把它合成到同一张位图上。
        if (drop_ && drop_->IsShown()) drop_->PaintTo(dc, drop_->GetPosition());
    }

    wxSize PreferredSize() const { return wxSize(860, 680); }

    // 冒烟取证专用：按 id 展开枚举项下拉（见 render_page_png 的 drop_id）。
    void OpenDropForTest(const std::string& id)
    {
        const int idx = FindItem(id);
        if (idx >= 0) OpenDrop(idx);
    }

private:
    // ---------------- 构建页面 ----------------
    void AddSection(const char* key, const char* def)
    {
        Item it; it.kind = Item::Kind::Section; it.label = Tr(key, def);
        items_.push_back(std::move(it));
    }
    void AddCheck(const char* id, bool on, const char* key, const char* def, bool enabled = true)
    {
        Item it; it.kind = Item::Kind::Check; it.id = id; it.on = on;
        it.enabled = enabled; it.label = Tr(key, def);
        items_.push_back(std::move(it));
    }
    void AddHint(const char* key, const char* def)
    {
        Item it; it.kind = Item::Kind::Hint; it.label = Tr(key, def);
        items_.push_back(std::move(it));
    }
    void AddField(const char* id, const char* key, const char* def, const std::string& value,
                  bool enabled = true)
    {
        Item it; it.kind = Item::Kind::Field; it.id = id; it.label = Tr(key, def);
        it.value = value; it.enabled = enabled;
        items_.push_back(std::move(it));
    }
    void AddCycle(const char* id, const char* key, const char* def, const std::string& value,
                  bool enabled = true)
    {
        Item it; it.kind = Item::Kind::Cycle; it.id = id; it.label = Tr(key, def);
        it.value = value; it.enabled = enabled;
        items_.push_back(std::move(it));
    }
    void AddRadio(const char* id, const char* key, const char* def,
                  std::vector<std::pair<std::string, std::string>> opts, int selected)
    {
        Item it; it.kind = Item::Kind::Radio; it.id = id; it.label = Tr(key, def);
        it.opts = std::move(opts); it.selected = selected;
        items_.push_back(std::move(it));
    }
    void AddKv(const char* key, const char* def, const std::string& value,
               std::vector<std::pair<std::string, std::string>> actions)
    {
        Item it; it.kind = Item::Kind::Kv; it.label = Tr(key, def);
        it.value = value; it.opts = std::move(actions);
        items_.push_back(std::move(it));
    }
    void AddActions(std::vector<std::pair<std::string, std::string>> actions)
    {
        Item it; it.kind = Item::Kind::Actions; it.opts = std::move(actions);
        items_.push_back(std::move(it));
    }

    // 中文字体当前档位文案（与下拉项一一对应）。
    static std::string CjkFontLabel()
    {
        const int i = ui_portable::cjk_font_index(g_cfg.cjk_font_name);
        if (i == 1) return uikit::ToU8(Tr("dlg.prefs.cjk_font_song", "思源宋体"));
        if (i == 2) return uikit::ToU8(Tr("dlg.prefs.cjk_font_system", "系统衬线"));
        return uikit::ToU8(Tr("dlg.prefs.cjk_font_yahei", "雅黑"));
    }

    static std::string F2(double v)
    {
        char b[32];
        std::snprintf(b, sizeof(b), "%.2f", v);
        return b;
    }

    static std::string F1(double v)
    {
        char b[32];
        std::snprintf(b, sizeof(b), "%.1f", v);
        return b;
    }

    void BuildPage()
    {
        switch (page_) {
        case 0: BuildGeneral(); break;
        case 1: BuildReading(); break;
        case 2: BuildAppearance(); break;
        case 3: BuildInterface(); break;
        case 4: BuildContent(); break;
        default: BuildKeys(); break;
        }
    }

    void BuildGeneral()
    {
        AddSection("dlg.prefs.section.tabs", "多标签页");
        AddCheck("enableTabs", g_cfg.enable_tabs,
                 "dlg.prefs.enable_tabs", "启用多标签页");
        AddHint("dlg.prefs.enable_tabs_hint",
                "关闭时开新书替换当前书，标签栏隐藏，启动不恢复上次标签。");

        AddSection("dlg.prefs.section.session", "启动与会话");
        AddCheck("rememberLastFile", g_cfg.remember_last_file,
                 "dlg.prefs.remember_last_file", "启动时打开上次的书");
        AddCheck("restoreTabs", g_cfg.restore_last_tabs,
                 "dlg.prefs.restore_tabs", "启动时恢复上次的标签", g_cfg.enable_tabs);
        AddField("mru_max", "dlg.prefs.mru_max", "最近书目上限",
                 std::to_string(g_cfg.mru_max));

        AddSection("dlg.prefs.section.default_reading", "新书默认阅读");
        const char* lk[4] = { "menu.reading.layout_single", "menu.reading.layout_facing",
                              "menu.reading.layout_book", "menu.reading.layout_comic" };
        const char* ld[4] = { "单页", "双页", "分栏", "漫画" };
        const int mode = std::clamp(g_cfg.default_layout_mode, 0, 3);
        AddCycle("defaultLayoutMode", "dlg.prefs.default_layout_mode", "默认布局",
                 Tr(lk[mode], ld[mode]));
        AddCheck("defaultContinuous", g_cfg.default_continuous,
                 "dlg.prefs.default_continuous", "默认连续显示");
        AddHint("dlg.prefs.default_reading_hint",
                "仅作新书初始值来源，不覆盖当前阅读中的布局选择。");
    }

    void BuildReading()
    {
        AddSection("dlg.prefs.section.type_size", "文字与段落");
        AddField("font_size", "dlg.prefs.font_size", "字号", std::to_string(g_cfg.font_size));
        AddField("line_height", "dlg.prefs.line_height", "行距", F1(g_cfg.line_height));
        AddField("paragraph_spacing", "dlg.prefs.para_space", "段距（px）",
                 std::to_string(g_cfg.paragraph_spacing_px));
        AddField("first_line_indent", "dlg.prefs.indent", "首行缩进（em）",
                 F1(g_cfg.first_line_indent_em));
        AddCheck("text_align_justify", g_cfg.text_align_justify,
                 "dlg.prefs.justify", "两端对齐");
        AddField("cjk_latin_spacing", "dlg.prefs.cjk_latin_gap", "中西文间距（em，0=关）",
                 F2(g_cfg.cjk_latin_spacing_em));

        AddSection("dlg.prefs.section.page", "页面");
        // 版心宽模式：固定宽度（默认，观感不变）/ 适应窗口（此时下面是「最大行宽上限」）。
        const int widthMode = g_cfg.width_mode ? 1 : 0;
        AddCycle("widthMode", "dlg.prefs.width_mode", "版心宽度模式",
                 Tr(widthMode ? "dlg.prefs.width_mode_fixed" : "dlg.prefs.width_mode_follow",
                    widthMode ? "固定宽度" : "适应窗口"));
        AddField("document_width", "dlg.prefs.doc_width", "版心宽度（px）",
                 std::to_string(g_cfg.document_width));
        {
            // 版心放不下时把「被裁切」显式化：固定宽度模式下窗口/界面缩放变小会导致
            // 版心超出可视宽（右侧被裁），用户常以为是 bug。仅提示，不改变行为。
            const int avail = ui_portable::settings_reading_avail_width();
            if (g_cfg.width_mode != 0 && avail > 0 && g_cfg.document_width > avail) {
                AddHint("dlg.prefs.width_overflow",
                        "当前窗口放不下该版心宽度（右侧会被裁切）：可切到「适应窗口」，"
                        "或用 Shift+滚轮 / 中键拖动横向查看。");
            }
        }

        {
            // 界面缩放（DPI 倍率）：与「字号」正交——只改 1 CSS px 折多少设备像素，
            // 不改字号设置值、不触发重排（视口 DIP 变化时由布局自然处理）。
            const std::string scaleText = g_cfg.ui_scale >= 100
                ? std::to_string(g_cfg.ui_scale) + "%"
                : Tr("dlg.prefs.ui_scale_follow_short", "跟随系统");
            AddCycle("uiScale", "dlg.prefs.ui_scale", "界面缩放（DPI）", scaleText);
            AddHint("dlg.prefs.ui_scale_hint",
                    "界面缩放只改变界面与正文在屏幕上的物理大小，不改变字号设置值；"
                    "「跟随系统」即使用 Windows 缩放。改完立即生效，无需重启。");
        }

        // SIMP-29：书内覆盖层。勾上后本页的排版项只对当前这本书生效（写进
        // [books.<书hash>]），取消即删除该书的覆盖项并立刻回到全局默认。
        // 无书时置灰——没有「当前书」就没有覆盖对象。
        AddCheck("bookCustomStyle", ui_portable::reading_book_custom(),
                 "dlg.prefs.book_custom", "本书使用自定义设置",
                 ui_portable::is_book_loaded());

        AddSection("dlg.prefs.section.font", "字体");
        AddCheck("enableEPUBFonts", g_cfg.enableEPUBFonts,
                 "dlg.prefs.enable_epub_fonts", "禁用书内嵌字体");
        AddCheck("bodyFontOverride", g_cfg.body_font_override,
                 "dlg.prefs.override_size", "忽略书内字号");
        AddCheck("bodyFontFamilyOverride", g_cfg.body_font_family_override,
                 "dlg.prefs.override_font", "忽略书内字体");
        AddKv("dlg.prefs.font_family", "字体族", g_cfg.font_name,
              { { "font", Tr("dlg.prefs.choose_family", "选择字体…") } });
        AddCycle("cjkFont", "dlg.prefs.cjk_font", "中文字体", CjkFontLabel());
        AddHint("dlg.prefs.font_name_hint",
                "部分书籍自带字体设置，勾选上面「忽略书内字体」后以你的选择为准；"
                "未勾选时书内字体优先。");

        AddSection("dlg.prefs.section.scroll", "滚动");
        AddCheck("enableScrollAnimation", g_cfg.enableScrollAnimation,
                 "dlg.prefs.smooth_scroll", "平滑滚动");
        AddField("autoscroll_px", "dlg.prefs.autoscroll_speed",
                 "自动滚屏速度（px/秒，0=关闭）", std::to_string(g_cfg.autoscroll_px));

        AddSection("dlg.prefs.section.interact", "悬停与预览");
        const bool hover = g_cfg.enableHoverPreview;
        AddCheck("enableHoverPreview", hover, "dlg.prefs.hover_preview", "启用悬停预览");
        AddCheck("tooltipCtrlHover", g_cfg.tooltipCtrlHover,
                 "dlg.prefs.tooltip_ctrl", "悬浮提示需按住 Ctrl 键", hover);
        AddField("tooltip_delay", "dlg.prefs.tooltip_delay", "提示延迟（ms）",
                 std::to_string(g_cfg.tooltip_delay_ms), hover);
        AddField("tooltip_width", "dlg.prefs.tooltip_width", "提示宽度（px）",
                 std::to_string(g_cfg.tooltip_width), hover);
    }

    void BuildAppearance()
    {
        AddSection("dlg.prefs.section.theme", "主题");
        const bool manual = g_cfg.theme_mode == 0;
        // 设计系统 v2（Gemini Helium 定稿）：只保留 spec §1 的三套主题。
        // 护眼绿/高对比不再出现在选择器里（预设 token 仍在 Core/Theme.cpp，
        // 旧配置读到 3/4 会在下次手动选择时归位到三套之一）。
        std::vector<std::pair<std::string, std::string>> themes = {
            { "theme_light", Tr("theme.paper", "Paper") },
            { "theme_sepia", Tr("theme.sepia", "Sepia") },
            { "theme_dark", Tr("theme.ink", "Ink") },
        };
        AddRadio("theme", "dlg.prefs.theme", "配色", std::move(themes),
                 manual ? std::clamp(g_cfg.theme_id, 0, 4) : -1);
        const char* mk[3] = { "theme.mode.manual", "theme.mode.system", "theme.mode.custom" };
        const char* md[3] = { "手动预设", "跟随系统深浅色", "自定义颜色" };
        const int tmode = std::clamp(g_cfg.theme_mode, 0, 2);
        AddCycle("themeMode", "theme.mode", "主题模式", Tr(mk[tmode], md[tmode]));
        {
            const char* ik[3] = { "dlg.prefs.image_dim_off", "dlg.prefs.image_dim_dim",
                                  "dlg.prefs.image_dim_darker" };
            const char* idf[3] = { "原样", "调暗", "更暗" };
            const int idim = std::clamp(g_cfg.image_dim, 0, 2);
            AddCycle("imageDim", "dlg.prefs.image_dim", "图片亮度（夜间）", Tr(ik[idim], idf[idim]));
        }
        AddHint("dlg.prefs.image_dim_hint",
                "只在暗色主题下压暗插图、漫画与封面（黑场保持不动），亮色主题一律原样；"
                "文字与公式线稿不参与，改完立即生效。");
        AddKv("theme.custom.entry", "自定义主题", "",
              { { "customtheme", Tr("theme.custom.edit", "编辑自定义主题…") } });

        AddSection("dlg.prefs.section.background", "背景图片");
        const std::string path = g_cfg.bg_image_path;
        const bool hasBg = !path.empty();
        std::vector<std::pair<std::string, std::string>> bgActs = {
            { "bgimage", Tr("dlg.browse", "浏览") } };
        if (hasBg) bgActs.push_back({ "bgclear", Tr("dlg.prefs.bg_clear", "清除") });
        AddKv("dlg.prefs.bg_image", "图片", hasBg ? path : std::string("\xE2\x80\x94"),
              std::move(bgActs));
        const char* bk[3] = { "dlg.prefs.bg_mode_tile", "dlg.prefs.bg_mode_stretch",
                              "dlg.prefs.bg_mode_center" };
        const char* bd[3] = { "平铺", "拉伸", "居中" };
        const int bmode = std::clamp(g_cfg.bg_image_mode, 0, 2);
        AddCycle("bgMode", "dlg.prefs.bg_mode", "填充方式", Tr(bk[bmode], bd[bmode]), hasBg);
        const int dim = static_cast<int>(std::clamp(g_cfg.bg_image_dim, 0.0f, 1.0f) * 100 + 0.5f);
        AddField("bg_dim", "dlg.prefs.bg_dim", "压暗程度（%）", std::to_string(dim), hasBg);
        AddHint("dlg.prefs.bg_hint", "背景图铺在纸面之下，压暗可提升正文可读性。");
    }

    void BuildInterface()
    {
        AddSection("dlg.prefs.section.panel", "面板");
        AddCheck("displayMenuBar", g_cfg.displayMenuBar,
                 "menu.view.menubar", "显示菜单栏");
        AddCheck("displayTOC", g_cfg.displayTOC, "dlg.prefs.show_toc", "显示目录");
        AddCheck("displayStatusBar", g_cfg.displayStatusBar,
                 "dlg.prefs.show_statusbar", "显示状态栏");
        AddCheck("displayScrollBar", g_cfg.displayScrollBar,
                 "dlg.prefs.show_scrollbar", "显示滚动条");

        AddSection("dlg.prefs.statusbar_items", "状态栏项目");
        static const char* const kItems[] = { "page", "progress", "frame_rate", "render_speed",
            "current", "format", "time", "font_size", "line_height", "doc_width", "zoom", "encoding",
            "open_time" };
        for (const char* k : kItems) {
            const std::string id = std::string("status_item_") + k;
            const std::string label = std::string(lang::tr(("status.item." + std::string(k)).c_str()));
            AddCheck(id.c_str(), g_cfg.status_item_visible(k), nullptr, label.c_str(),
                     g_cfg.displayStatusBar);
            // 上一行用显式文案构造：AddCheck 的 key 为空时直接使用 def。
        }
    }

    void BuildContent()
    {
        AddSection("dlg.prefs.section.content", "内容渲染");
        AddCheck("enableCSS", g_cfg.enableCSS, "dlg.prefs.enable_css", "启用书内 CSS");
        AddCheck("enableGlobalCSS", g_cfg.enableGlobalCSS,
                 "dlg.prefs.enable_global_css", "启用全局 CSS（数据目录 user.css）");

        AddSection("dlg.prefs.section.storage", "存储");
        AddKv("dlg.prefs.data_dir_cur", "当前数据位置",
              ui_portable::settings_effective_data_dir(),
              { { "opendata", Tr("dlg.prefs.data_dir_open", "打开数据目录") } });
        AddKv("dlg.prefs.data_dir", "自定义数据位置",
              g_cfg.data_dir.empty() ? std::string("\xE2\x80\x94") : g_cfg.data_dir,
              { { "datadir", Tr("dlg.browse", "浏览") } });
        AddHint("dlg.prefs.data_dir_hint_short",
                "切换目录后旧记录文件会自动复制；下次启动生效。");

        AddSection("dlg.prefs.section.advanced", "高级");
        AddKv("", "setting.toml", "",
              { { "advanced", Tr("menu.settings.advanced", "用编辑器打开 setting.toml") } });
        AddHint("dlg.prefs.advanced_hint",
                "全部键位的兜底入口；直接修改后重启生效。");
    }

    void BuildKeys()
    {
        AddSection("dlg.prefs.section.keys", "按键绑定");
        for (std::size_t i = 0; i < accel::count(); ++i) {
            const auto& d = accel::table()[i];
            const auto it = g_cfg.keys.find(d.key);
            const std::string gesture = it != g_cfg.keys.end() ? it->second : std::string(d.def);
            Item item;
            item.kind = Item::Kind::Field;
            item.id = std::string("key_") + d.key;
            item.label = std::string(lang::tr(d.labelKey));
            item.value = gesture;
            items_.push_back(std::move(item));
        }
        AddHint("dlg.prefs.keys_hint",
                "手势格式 Ctrl+Shift+字母/F 键/方向键；留空禁用；重复手势会冲突。改动下次启动生效。");
        AddActions({ { "keysreset", Tr("dlg.prefs.keys_reset", "恢复默认") },
                     { "keyhelp", Tr("shortcut.help.button", "快捷键帮助…") } });
    }

    // ---------------- 布局 ----------------
    int S(int v) const { return static_cast<int>(v * (GetDPI().y > 0 ? GetDPI().y / 96.0 : 1.0) + 0.5); }

    int HeaderH() const { return S(84); }
    // 左栏硬边界 168 DIP（SIMP-100：最宽译文 ru「Сочетания клавиш」120.3，文本起点
    // x=16+18=34，右缘 154.3 → 右内边距 13.7）。再窄就装不下，不许回退到 208。
    int SidebarW() const { return S(168); }
    int NavTop() const { return S(96); }
    int NavH() const { return S(40); }
    int RowH() const { return S(48); }
    int HintH() const { return S(31); }
    int CardPad() const { return S(7); }
    int InnerPadX() const { return S(18); }

    int ContentX() const { return SidebarW() + S(40); }
    int ContentW() const
    {
        return std::max(S(320), GetClientSize().x - ContentX() - S(34) - S(6));
    }

    void LayoutItems()
    {
        const wxSize sz = GetClientSize();
        if (sz.x <= 0 || sz.y <= 0) return;
        navRects_.assign(kPages, wxRect());
        for (int i = 0; i < kPages; ++i)
            navRects_[i] = wxRect(S(16), NavTop() + i * NavH(), SidebarW() - S(32), NavH() - S(4));

        doneRect_ = wxRect(sz.x - S(40) - S(82), S(26), S(82), S(36));

        const int count = static_cast<int>(items_.size());
        int y = HeaderH() + S(4);
        int sectionAt = -1;
        int cardTop = 0;
        bool hasCard = false;
        bool firstRow = true;
        auto closeCard = [&](int bottom) {
            if (sectionAt >= 0) {
                cards_.push_back(wxRect(ContentX(), cardTop, ContentW(),
                                        std::max(S(8), bottom - cardTop)));
                sectionAt = -1;
                hasCard = true;
            }
        };
        cards_.clear();

        for (int i = 0; i < count; ++i) {
            Item& it = items_[static_cast<size_t>(i)];
            it.divider = false;
            it.lines.clear();
            if (it.kind == Item::Kind::Section) {
                closeCard(y);
                if (hasCard) y += S(18);
                it.rect = wxRect(ContentX(), y, ContentW(), S(34));
                y += S(34);
                sectionAt = i;
                cardTop = y;
                y += CardPad();
                firstRow = true;
                continue;
            }
            if (it.kind != Item::Kind::Hint && it.kind != Item::Kind::Actions) {
                if (!firstRow) it.divider = true;
                firstRow = false;
            }
            const int innerX = ContentX() + InnerPadX();
            const int innerW = ContentW() - InnerPadX() * 2;
            switch (it.kind) {
            case Item::Kind::Hint: {
                wxScreenDC mdc;
                uikit::Canvas cv(mdc);
                const wxFont f = uikit::FontPxExact(design_metrics::legacy::kFont9_5);
                it.lines = WrapText(cv, U8(it.label), f, innerW - S(4));
                const int lineH = S(20);
                const int h = std::max(HintH(), S(4) + std::max<int>(1, static_cast<int>(it.lines.size())) * lineH);
                it.rect = wxRect(innerX, y, innerW, h);
                y += h;
                break;
            }
            case Item::Kind::Radio: {
                const int optRows = (static_cast<int>(it.opts.size()) + 1) / 2;
                it.rect = wxRect(innerX, y, innerW, S(30) + optRows * S(32) + S(8));
                it.optRects.clear();
                const int colW = innerW / 2;
                const int baseY = y + S(30);
                for (std::size_t k = 0; k < it.opts.size(); ++k) {
                    const int col = static_cast<int>(k) % 2;
                    const int row = static_cast<int>(k) / 2;
                    it.optRects.push_back(wxRect(innerX + col * colW, baseY + row * S(32),
                                                 colW - S(10), S(28)));
                }
                y = it.rect.GetBottom();
                break;
            }
            case Item::Kind::Cycle: {
                // ctrl 必须在布局期就位：点击/取证先于绘制，DrawItem 再算一次会晚一拍。
                it.rect = wxRect(innerX, y, innerW, RowH());
                wxScreenDC mdc;
                uikit::Canvas cv(mdc);
                const wxFont f = uikit::FontPx(design_metrics::kFontControl);
                const int cw = cv.Measure(U8(it.value), f).x + S(58);
                const int ch = S(32);
                it.ctrl = wxRect(innerX + innerW - cw, y + (RowH() - ch) / 2, cw, ch);
                y += RowH();
                break;
            }
            case Item::Kind::Actions:
                it.rect = wxRect(innerX, y, innerW, S(54));
                it.actRects.clear();
                {
                    int ax = innerX + innerW;
                    wxScreenDC mdc;
                    uikit::Canvas cv(mdc);
                    const wxFont f = uikit::FontPx(design_metrics::kFontControl);
                    for (auto rit = it.opts.rbegin(); rit != it.opts.rend(); ++rit) {
                        const int w = cv.Measure(U8(rit->second), f).x + S(28);
                        ax -= w;
                        it.actRects.insert(it.actRects.begin(),
                                           wxRect(ax, y + S(9), w, S(34)));
                        ax -= S(10);
                    }
                }
                y = it.rect.GetBottom();
                break;
            default:
                it.rect = wxRect(innerX, y, innerW, RowH());
                y += RowH();
                break;
            }
        }
        closeCard(y);
        contentH_ = y + S(26);
        scroll_ = std::clamp(scroll_, 0, MaxScroll());
    }

    int ViewH() const { return std::max(1, GetClientSize().y - HeaderH()); }
    int MaxScroll() const { return std::max(0, contentH_ - ViewH()); }

    int RowAt(const wxPoint& p, int* opt = nullptr, int* act = nullptr) const
    {
        if (opt) *opt = -1;
        if (act) *act = -1;
        const int cy = p.y + scroll_;
        for (std::size_t i = 0; i < items_.size(); ++i) {
            const Item& it = items_[i];
            if (!it.rect.Contains(wxPoint(p.x, cy))) continue;
            if (opt) {
                for (std::size_t k = 0; k < it.optRects.size(); ++k)
                    if (it.optRects[k].Contains(wxPoint(p.x, cy))) { *opt = static_cast<int>(k); break; }
            }
            if (act) {
                for (std::size_t k = 0; k < it.actRects.size(); ++k)
                    if (it.actRects[k].Contains(wxPoint(p.x, cy))) { *act = static_cast<int>(k); break; }
            }
            return static_cast<int>(i);
        }
        return -1;
    }

    int FieldAt(int idx) const
    {
        if (idx < 0) return -1;
        const Item& it = items_[static_cast<size_t>(idx)];
        const wxPoint pt = ScreenToClient(wxGetMousePosition());
        const int cy = pt.y + scroll_;
        if ((it.kind == Item::Kind::Field || it.kind == Item::Kind::Cycle ||
             it.kind == Item::Kind::Kv) &&
            it.ctrl.Contains(wxPoint(pt.x, cy)))
            return idx;
        return -1;
    }

    // ---------------- 绘制 ----------------
    void RenderTo(wxDC& dc)
    {
        const bool tr = std::getenv("SR_PAINT_TRACE") != nullptr;
        const auto r0 = std::chrono::steady_clock::now();
        auto stage = [tr, r0](const char* name, auto since) {
            if (!tr) return;
            const auto now = std::chrono::steady_clock::now();
            std::fprintf(stderr, "[set]   %s=%.1f\n", name,
                         std::chrono::duration<double, std::milli>(now - since).count());
            std::fflush(stderr);
        };
        const wxSize sz = GetClientSize();
        const theme::ThemeTokens& t = theme::current();
        uikit::Canvas cv(dc);

        dc.SetBackground(wxBrush(Col(t.window_bg)));
        dc.Clear();

        const auto r1 = std::chrono::steady_clock::now();
        DrawSidebar(cv, sz, t);
        stage("sidebar", r1);
        const auto r2 = std::chrono::steady_clock::now();
        DrawHeader(cv, t);
        stage("header", r2);

        // 内容滚动区：扁平排版——区块之间只用留白与 1px 发丝线区隔，
        // 不再铺整块卡片底色（"不要用大背景"）。
        dc.SetClippingRegion(0, HeaderH(), sz.x, std::max(0, sz.y - HeaderH()));
        for (const wxRect& card : cards_) {
            wxRect r = card; r.y -= scroll_;
            if (r.GetBottom() < HeaderH() || r.y > sz.y) continue;
            cv.Line(r.x, r.GetBottom(), r.GetRight(), r.GetBottom(),
                    Col(t.border), 1.0);
        }
        for (std::size_t i = 0; i < items_.size(); ++i)
            DrawItem(cv, static_cast<int>(i), t, sz);
        stage("items", r2);
        DrawFieldCaret(cv, t);
        dc.DestroyClippingRegion();

        DrawScrollbar(cv, sz, t);
        UpdateSinkCaret();
        stage("total", r0);
    }

    void DrawSidebar(uikit::Canvas& cv, const wxSize& sz, const theme::ThemeTokens& t)
    {
        const int w = SidebarW();
        cv.Rect(wxRect(0, 0, w, sz.y), Col(t.window_bg));
        cv.Line(w - 1, 0, w - 1, sz.y, Col(t.border), 1.0);

        // 品牌字标：accent 书脊条 + 文字（应用图标只保留在标题栏，不在侧栏重复）。
        cv.Round(wxRect(S(24), S(26), S(4), S(34)), S(design_metrics::legacy::kRadius2), Col(t.accent));
        cv.Text(U8(Tr("dlg.prefs.title", "偏好设置")), S(38), S(23),
                uikit::FontPxExact(design_metrics::legacy::kFont14_5, true), Col(t.text_primary));
        const std::string app = g_cfg.appName.empty() ? "Simple Reader" : g_cfg.appName;
        cv.Text(U8(app), S(38), S(52), uikit::FontPxExact(design_metrics::legacy::kFont9_5), Col(t.text_secondary));

        const char* navKeys[kPages] = { "dlg.nav.general", "dlg.nav.reading",
            "dlg.nav.appearance", "dlg.nav.interface", "dlg.nav.content", "dlg.nav.keys" };
        const char* navDefs[kPages] = { "常规", "阅读", "外观", "界面", "内容与数据", "快捷键" };
        for (int i = 0; i < kPages; ++i) {
            const wxRect& r = navRects_[static_cast<size_t>(i)];
            const bool sel = i == page_;
            const bool hot = i == hoverNav_ && !sel;
            if (sel) {
                cv.Round(r, S(design_metrics::kRadius8), Col(t.accent_soft));
                cv.Round(wxRect(r.x + S(3), r.y + S(9), S(3), r.height - S(18)), S(design_metrics::legacy::kRadius2), Col(t.accent));
            } else if (hot) {
                cv.Round(r, S(design_metrics::kRadius8), Col(t.hover_bg));
            }
            cv.Text(U8(Tr(navKeys[i], navDefs[i])),
                    r.x + S(18), r.y + (r.height - cv.Measure(wxT("X"), uikit::FontPxExact(design_metrics::legacy::kFont11)).y) / 2,
                    uikit::FontPxExact(design_metrics::legacy::kFont11, sel), Col(sel ? t.text_primary : t.text_secondary));
        }
    }

    void DrawHeader(uikit::Canvas& cv, const theme::ThemeTokens& t)
    {
        const char* navKeys[kPages] = { "dlg.nav.general", "dlg.nav.reading",
            "dlg.nav.appearance", "dlg.nav.interface", "dlg.nav.content", "dlg.nav.keys" };
        const char* navDefs[kPages] = { "常规", "阅读", "外观", "界面", "内容与数据", "快捷键" };
        cv.Text(U8(Tr(navKeys[page_], navDefs[page_])), ContentX(), S(24),
                uikit::FontPx(design_metrics::kFontDisplay, true), Col(t.text_primary));
        cv.Text(U8(Tr("dlg.prefs.subtitle", "更改会立即生效并保存")),
                ContentX(), S(55), uikit::FontPxExact(design_metrics::legacy::kFont9_5), Col(t.text_secondary));

        const bool hot = doneHover_;
        wxColour fill = Col(t.accent);
        if (hot) {
            const ColorRGBA8 black{ 255, 0, 0, 0 };
            fill = uikit::Mix(t.accent, black, 12);
        }
        cv.Line(ContentX(), S(79), ContentX() + ContentW(), S(79), Col(t.border), 1.0);
        cv.Round(doneRect_, S(design_metrics::legacy::kRadius18), fill);
        const wxFont f = uikit::FontPx(design_metrics::kFontControl, true);
        const wxSize ext = cv.Measure(U8(Tr("dlg.prefs.close", "完成")), f);
        cv.Text(U8(Tr("dlg.prefs.close", "完成")),
                doneRect_.x + (doneRect_.width - ext.x) / 2,
                doneRect_.y + (doneRect_.height - ext.y) / 2, f, OnAccent(t));
    }

    void DrawItem(uikit::Canvas& cv, int idx, const theme::ThemeTokens& t, const wxSize& sz)
    {
        Item& it = items_[static_cast<size_t>(idx)];
        wxRect r = it.rect;
        r.y -= scroll_;
        if (r.GetBottom() < HeaderH() || r.y > sz.y) return;

        const wxFont fBody = uikit::FontPx(design_metrics::kFontControl);
        const wxFont fSmall = uikit::FontPxExact(design_metrics::legacy::kFont9_5);
        const wxColour textC = Col(it.enabled ? t.text_primary : t.text_secondary);

        if (it.divider) {
            const int x1 = ContentX() + InnerPadX();
            const int x2 = x1 + std::max(0, ContentW() - InnerPadX() * 2);
            cv.Line(x1, r.y, x2, r.y, Col(t.border), 1.0);
        }

        switch (it.kind) {
        case Item::Kind::Section: {
            cv.Circle(r.x + S(3), r.y + r.height / 2, S(2.5), Col(t.accent));
            cv.Text(U8(it.label), r.x + S(13),
                    r.y + (r.height - cv.Measure(U8(it.label), uikit::FontPxExact(design_metrics::legacy::kFont10, true)).y) / 2,
                    uikit::FontPxExact(design_metrics::legacy::kFont10, true), Col(t.text_secondary));
            break;
        }
        case Item::Kind::Hint: {
            const int lineH = S(20);
            for (size_t k = 0; k < it.lines.size(); ++k)
                cv.Text(it.lines[k], r.x, r.y + S(4) + static_cast<int>(k) * lineH,
                        fSmall, Col(t.text_secondary));
            break;
        }
        case Item::Kind::Check: {
            const bool hot = hoverIdx_ == idx;
            if (hot) {
                wxRect h = r; h.Deflate(S(8), S(5));
                cv.Round(h, S(design_metrics::kRadius8), Col(t.hover_bg));
            }
            const int bs = S(20);
            const int bx = r.x + S(2);
            const int by = r.y + (r.height - bs) / 2;
            it.ctrl = wxRect(bx, it.rect.y + (r.height - bs) / 2, bs, bs);
            if (it.on) {
                cv.Round(wxRect(bx, by, bs, bs), S(design_metrics::kRadius6), Col(t.accent));
                cv.Checkmark(bx, by, bs, bs, OnAccent(t), S(2));
            } else {
                cv.Round(wxRect(bx, by, bs, bs), S(design_metrics::kRadius6), Col(t.window_bg));
                cv.RoundStroke(wxRect(bx, by, bs, bs), S(design_metrics::kRadius6), Col(it.enabled ? t.border_control : t.track_bg), 1.2);
            }
            cv.Text(U8(it.label), bx + bs + S(14),
                    r.y + (r.height - cv.Measure(U8(it.label), fBody).y) / 2, fBody, textC);
            break;
        }
        case Item::Kind::Field: {
            const int fw = it.id.rfind("key_", 0) == 0 ? S(210) : S(180);
            const int fh = S(34);
            const int fx = r.x + r.width - fw;
            const int fy = r.y + (r.height - fh) / 2;
            it.ctrl = wxRect(fx, it.rect.y + (r.height - fh) / 2, fw, fh);
            const bool active = it.id == activeId_;
            wxColour bg = Col(t.window_bg);
            if (!it.enabled) bg = Col(t.status_bg);
            cv.Round(wxRect(fx, fy, fw, fh), S(design_metrics::kRadius8), bg);
            cv.RoundStroke(wxRect(fx, fy, fw, fh), S(design_metrics::kRadius8), Col(active ? t.accent : (it.enabled ? t.border_control : t.track_bg)), active ? 1.8 : 1.1);

            cv.Text(U8(it.label), r.x,
                    r.y + (r.height - cv.Measure(U8(it.label), fBody).y) / 2, fBody, textC);

            const int padX = S(10);
            const int tx = fx + padX;
            const int ty = fy + (fh - cv.Measure(wxT("X"), fBody).y) / 2;
            // 选区（仅活动字段）。
            if (active && sink_.ctrl()) {
                const wxString val = U8(it.value);
                const long a = sink_.SelFrom(), b = sink_.SelTo();
                if (a != b) {
                    const int sx = tx + cv.Measure(val.Left(std::min<long>(a, b)), fBody).x;
                    const int ex = tx + cv.Measure(val.Left(std::max<long>(a, b)), fBody).x;
                    cv.Round(wxRect(sx, fy + S(5), std::max(1, ex - sx), fh - S(10)), S(design_metrics::kRadius3), Col(t.accent_soft));
                }
            }
            cv.Text(uikit::Ellipsize(cv, U8(it.value), fBody, fw - padX * 2),
                    tx, ty, fBody, Col(it.enabled ? t.text_primary : t.text_secondary));
            break;
        }
        case Item::Kind::Cycle: {
            const wxFont f = uikit::FontPx(design_metrics::kFontControl);
            const int textW = cv.Measure(U8(it.value), f).x;
            const int cw = textW + S(58);
            const int ch = S(32);
            const int cx = r.x + r.width - cw;
            const int cy = r.y + (r.height - ch) / 2;
            it.ctrl = wxRect(cx, it.rect.y + (r.height - ch) / 2, cw, ch);
            const bool hot = hoverIdx_ == idx;
            cv.Round(wxRect(cx, cy, cw, ch), S(design_metrics::kRadius8), Col(it.enabled ? t.window_bg : t.status_bg));
            cv.RoundStroke(wxRect(cx, cy, cw, ch), S(design_metrics::kRadius8), Col(hot && it.enabled ? t.accent : (it.enabled ? t.border_control : t.track_bg)), hot && it.enabled ? 1.6 : 1.1);
            cv.Text(U8(it.value), cx + S(13), cy + (ch - cv.Measure(U8(it.value), f).y) / 2,
                    f, textC);
            cv.Chevron(cx + cw - S(17), cy + ch / 2, S(9), true,
                       Col(it.enabled ? t.text_secondary : t.track_bg), 1.6);
            cv.Text(U8(it.label), r.x,
                    r.y + (r.height - cv.Measure(U8(it.label), fBody).y) / 2, fBody, textC);
            break;
        }
        case Item::Kind::Radio: {
            cv.Text(U8(it.label), r.x, r.y + S(4), fBody, Col(t.text_primary));
            const wxFont f = uikit::FontPx(design_metrics::kFontControl);
            for (std::size_t k = 0; k < it.opts.size() && k < it.optRects.size(); ++k) {
                wxRect o = it.optRects[k]; o.y -= scroll_;
                const int rr = S(9);
                const int ox = o.x + S(2);
                const int oy = o.y + o.height / 2;
                if (hoverIdx_ == idx && hoverOpt_ == static_cast<int>(k)) {
                    wxRect hb = o; hb.x -= S(6); hb.width += S(10);
                    cv.Round(hb, S(design_metrics::kRadius6), Col(t.hover_bg));
                }
                if (k == static_cast<std::size_t>(it.selected)) {
                    cv.CircleStroke(ox + rr, oy, rr, Col(t.accent), S(2));
                    cv.Circle(ox + rr, oy, S(4), Col(t.accent));
                } else {
                    cv.CircleStroke(ox + rr, oy, rr, Col(t.border_control), 1.4);
                }
                cv.Text(U8(it.opts[k].second), ox + rr * 2 + S(10),
                        o.y + (o.height - cv.Measure(U8(it.opts[k].second), f).y) / 2,
                        f, Col(k == static_cast<std::size_t>(it.selected)
                                  ? t.text_primary : t.text_secondary));
            }
            break;
        }
        case Item::Kind::Kv: {
            const wxFont f = uikit::FontPx(design_metrics::kFontControl);
            cv.Text(U8(it.label), r.x,
                    r.y + (r.height - cv.Measure(U8(it.label), f).y) / 2, f, Col(t.text_primary));

            int ax = r.x + r.width - S(2);
            it.actRects.clear();
            for (auto rit = it.opts.rbegin(); rit != it.opts.rend(); ++rit) {
                const int w = cv.Measure(U8(rit->second), f).x + S(6);
                ax -= w;
                it.actRects.insert(it.actRects.begin(),
                                   wxRect(ax, it.rect.y, w, it.rect.height));
                ax -= S(18);
            }
            // 右侧说明：在链接左侧，从右往左排好后占用剩余宽度。
            const int valueRight = ax;
            const int labelRight = r.x + cv.Measure(U8(it.label), f).x + S(18);
            const int valueW = std::max(0, valueRight - labelRight);
            if (!it.value.empty()) {
                const wxString val = uikit::Ellipsize(cv, U8(it.value), f, valueW);
                const int vw = cv.Measure(val, f).x;
                cv.Text(val, valueRight - vw,
                        r.y + (r.height - cv.Measure(val, f).y) / 2, f, Col(t.text_secondary));
            }
            // 链接。
            for (std::size_t k = 0; k < it.actRects.size(); ++k) {
                wxRect a = it.actRects[k]; a.y -= scroll_;
                const wxString label = U8(it.opts[k].second);
                const wxColour c = hoverActIdx_ == idx && hoverAct_ == static_cast<int>(k)
                    ? uikit::Mix(t.accent, t.text_primary, 25) : Col(t.accent);
                const int ty = a.y + (a.height - cv.Measure(label, f).y) / 2;
                cv.Text(label, a.x, ty, f, c);
                if (hoverActIdx_ == idx && hoverAct_ == static_cast<int>(k))
                    cv.Line(a.x, ty + cv.Measure(label, f).y, a.x + cv.Measure(label, f).x,
                            ty + cv.Measure(label, f).y, c, 1.0);
            }
            break;
        }
        case Item::Kind::Actions: {
            const wxFont f = uikit::FontPx(design_metrics::kFontControl, true);
            for (std::size_t k = 0; k < it.opts.size() && k < it.actRects.size(); ++k) {
                wxRect a = it.actRects[k]; a.y -= scroll_;
                const bool hot = hoverActIdx_ == idx && hoverAct_ == static_cast<int>(k);
                cv.Round(a, S(design_metrics::kRadius8), Col(hot ? t.accent_soft : t.window_bg));
                cv.RoundStroke(a, S(design_metrics::kRadius8), Col(hot ? t.accent : t.border_control), hot ? 1.5 : 1.0);
                const wxString label = U8(it.opts[k].second);
                cv.Text(label, a.x + (a.width - cv.Measure(label, f).x) / 2,
                        a.y + (a.height - cv.Measure(label, f).y) / 2, f,
                        Col(t.text_primary));
            }
            break;
        }
        }
        if (keyFocus_ && idx == focusIdx_) DrawFocusRing(cv, it, r, t);
    }

    void DrawFocusRing(uikit::Canvas& cv, const Item& it, const wxRect& r,
                       const theme::ThemeTokens& t)
    {
        // C26：环色统一 focus_ring（Captain 裁决），形状差异走参数。
        auto ring_for = [&](int insetX, int insetY, int radius) {
            uikit::FocusRing ring;
            ring.color = Col(t.focus_ring);
            ring.width = 1.6;
            ring.insetLeft = ring.insetRight = -insetX;
            ring.insetTop = ring.insetBottom = -insetY;
            ring.radius = radius;
            return ring;
        };
        switch (it.kind) {
        case Item::Kind::Check:
            uikit::DrawFocusRing(cv, r, ring_for(S(6), S(4), S(8)));
            break;
        case Item::Kind::Field:
        case Item::Kind::Cycle: {
            wxRect ctrl = it.ctrl; ctrl.y -= scroll_;
            uikit::DrawFocusRing(cv, ctrl, ring_for(S(2), S(2), S(10)));
            break;
        }
        case Item::Kind::Radio: {
            if (it.optRects.empty()) break;
            const int k = std::clamp(it.selected, 0, static_cast<int>(it.optRects.size()) - 1);
            wxRect o = it.optRects[static_cast<std::size_t>(k)];
            o.y -= scroll_;
            uikit::DrawFocusRing(cv, o, ring_for(S(4), S(2), S(6)));
            break;
        }
        case Item::Kind::Kv:
        case Item::Kind::Actions: {
            if (it.actRects.empty()) break;
            const int k = std::clamp(focusAct_, 0, static_cast<int>(it.actRects.size()) - 1);
            wxRect a = it.actRects[static_cast<std::size_t>(k)];
            a.y -= scroll_;
            uikit::DrawFocusRing(cv, a, ring_for(S(1), S(1), S(7)));
            break;
        }
        default:
            break;
        }
    }

    // 活动字段的自绘光标：系统 caret 在 1px 承接器 + 高 DPI 下不可见，
    // 因此由面板按插入点画竖线并按系统节奏闪烁；值/插入点变化时重置为可见。
    void DrawFieldCaret(uikit::Canvas& cv, const theme::ThemeTokens& t)
    {
        const bool editing = !activeId_.empty();
        const bool focused = editing && sink_.IsFocused();
        caret_.SetActive(focused);
        if (!editing) { caretKey_.clear(); return; }
        const int idx = FindItem(activeId_);
        if (idx < 0) return;
        const Item& it = items_[static_cast<std::size_t>(idx)];
        const wxString val = U8(it.value);
        const long caret = std::clamp<long>(sink_.InsertionPoint(), 0, val.length());
        const wxString key = U8(activeId_) + wxT("\n") + val + wxT("\n") +
                             wxString::Format(wxT("%ld"), caret);
        if (key != caretKey_) { caretKey_ = key; caret_.Kick(); }
        const wxString preedit = sink_.Preedit();
        const bool composing = !preedit.empty();
        if (!focused || (!caret_.Visible() && !composing)) return;
        wxRect c = it.ctrl;
        c.y -= scroll_;
        if (c.GetBottom() < HeaderH() || c.y > GetClientSize().y) return;
        const wxFont f = uikit::FontPx(design_metrics::kFontControl);
        const int prefix = cv.Measure(val.Left(static_cast<size_t>(caret)), f).x;
        const int pad = S(10);
        int x = c.x + pad + prefix;
        x = std::clamp(x, c.x + pad, c.x + c.width - S(6));
        const int h = std::max(S(16), cv.Measure(wxT("X"), f).y);
        const int y = c.y + (c.height - h) / 2;
        if (composing) {
            uikit::DrawPreedit(cv, x, y, preedit, f, Col(t.text_primary), Col(t.accent));
            x += uikit::PreeditCaretOffset(cv, preedit, sink_.PreeditCaret(), f);
        }
        cv.Line(x, y, x, y + h, Col(t.text_primary), 1.6);
    }

    void DrawScrollbar(uikit::Canvas& cv, const wxSize& sz, const theme::ThemeTokens& t)
    {
        if (MaxScroll() <= 0) return;
        const int x = sz.x - S(10);
        const int y = HeaderH() + S(6);
        const int h = std::max(S(20), sz.y - y - S(12));
        const int thumbH = std::max(S(36), h * ViewH() / std::max(1, contentH_));
        const int span = std::max(1, h - thumbH);
        const int ty = y + span * scroll_ / std::max(1, MaxScroll());
        cv.Round(wxRect(x, y, S(5), h), S(design_metrics::legacy::kRadius2_5), Col(t.track_bg));
        cv.Round(wxRect(x, ty, S(5), thumbH), S(design_metrics::legacy::kRadius2_5), Col(t.border));
    }

    // ---------------- 下拉菜单 ----------------
    std::vector<wxString> CycleLabels(const std::string& id) const
    {
        std::vector<wxString> out;
        if (id == "themeMode") {
            out = { U8(Tr("theme.mode.manual", "手动预设")),
                    U8(Tr("theme.mode.system", "跟随系统深浅色")),
                    U8(Tr("theme.mode.custom", "自定义颜色")) };
        } else if (id == "defaultLayoutMode") {
            out = { U8(Tr("menu.reading.layout_single", "单页")),
                    U8(Tr("menu.reading.layout_facing", "双页")),
                    U8(Tr("menu.reading.layout_book", "分栏")),
                    U8(Tr("menu.reading.layout_comic", "漫画")) };
        } else if (id == "widthMode") {
            out = { U8(Tr("dlg.prefs.width_mode_follow", "适应窗口")),
                    U8(Tr("dlg.prefs.width_mode_fixed", "固定宽度")) };
        } else if (id == "uiScale") {
            out = { U8(Tr("dlg.prefs.ui_scale_follow", "跟随系统")),
                    U8("100%"), U8("125%"), U8("150%"), U8("175%"), U8("200%") };
        } else if (id == "bgMode") {
            out = { U8(Tr("dlg.prefs.bg_mode_tile", "平铺")),
                    U8(Tr("dlg.prefs.bg_mode_stretch", "拉伸")),
                    U8(Tr("dlg.prefs.bg_mode_center", "居中")) };
        } else if (id == "cjkFont") {
            out = { U8(Tr("dlg.prefs.cjk_font_yahei", "雅黑")),
                    U8(Tr("dlg.prefs.cjk_font_song", "思源宋体")),
                    U8(Tr("dlg.prefs.cjk_font_system", "系统衬线")) };
        } else if (id == "imageDim") {
            out = { U8(Tr("dlg.prefs.image_dim_off", "原样")),
                    U8(Tr("dlg.prefs.image_dim_dim", "调暗")),
                    U8(Tr("dlg.prefs.image_dim_darker", "更暗")) };
        }
        return out;
    }

    int CycleCurrentIndex(const std::string& id) const
    {
        if (id == "themeMode") return std::clamp(g_cfg.theme_mode, 0, 2);
        if (id == "defaultLayoutMode") return std::clamp(g_cfg.default_layout_mode, 0, 3);
        if (id == "widthMode") return g_cfg.width_mode ? 1 : 0;
        if (id == "bgMode") return std::clamp(g_cfg.bg_image_mode, 0, 2);
        if (id == "imageDim") return std::clamp(g_cfg.image_dim, 0, 2);
        if (id == "cjkFont") return ui_portable::cjk_font_index(g_cfg.cjk_font_name);
        return 0;
    }

    void CloseDrop()
    {
        if (!drop_) return;
        DropMenu* d = drop_;
        drop_ = nullptr;
        dropId_.clear();
        d->Hide();
        // CloseDrop 可能正在 DropMenu 自己的 onPick/onCancel 里执行：兼容层的 Destroy()
        // 是同步 delete，直接销毁会把正在运行的闭包（含 id 捕获）一起释放。推迟一轮。
        wxTheApp->CallAfter([d] { d->Destroy(); });
        Refresh(false);
    }

    void OpenDrop(int idx)
    {
        if (idx < 0 || idx >= static_cast<int>(items_.size())) return;
        const Item& it = items_[static_cast<size_t>(idx)];
        std::vector<wxString> labels = CycleLabels(it.id);
        if (labels.empty()) return;
        CloseDrop();

        wxRect c = it.ctrl;
        c.y -= scroll_;
        const wxSize sz = GetClientSize();
        wxClientDC dc(this);
        uikit::Canvas cv(dc);
        const wxFont f = uikit::FontPxExact(design_metrics::legacy::kFont11);
        int w = std::max(c.width, S(180));
        for (const wxString& l : labels)
            w = std::max(w, cv.Measure(l, f).x + S(54));
        drop_ = new DropMenu(this, std::move(labels), CycleCurrentIndex(it.id));
        dropId_ = it.id;
        const int h = drop_->PreferredH();
        const int x = std::clamp(c.x + c.width - w, SidebarW() + S(4),
                                 std::max(SidebarW() + S(4), sz.x - w - S(10)));
        int y = c.y + c.height + S(4);
        if (y + h > sz.y - S(8))
            y = std::max(HeaderH() + S(4), c.y - h - S(4));  // 底部空间不足时向上翻
        drop_->SetSize(x, y, w, h);
        drop_->onPick = [this, id = it.id](int pick) {
            ScheduleApply(ui_portable::on_settings_cycle_set(id, pick));
            Rebuild();   // 内含 CloseDrop
            SetFocus();
        };
        drop_->onCancel = [this] {
            CloseDrop();
            SetFocus();
            keyFocus_ = true;
            Refresh(false);
        };
        drop_->Show();
        drop_->Raise();
        drop_->Refresh(false);
        drop_->SetFocus();
    }

    // ---------------- 输入 ----------------
    void SetHover(int idx, int opt, int act = -1)
    {
        if (hoverIdx_ == idx && hoverOpt_ == opt && hoverAct_ == act) return;
        hoverIdx_ = idx; hoverOpt_ = opt; hoverAct_ = act;
        Refresh(false);
    }

    void OnMotion(wxMouseEvent& e)
    {
        const wxPoint p = e.GetPosition();
        int nav = -1;
        for (int i = 0; i < kPages; ++i)
            if (navRects_[static_cast<size_t>(i)].Contains(p)) { nav = i; break; }
        if (nav != hoverNav_) { hoverNav_ = nav; Refresh(false); }

        bool done = doneRect_.Contains(p);
        if (done != doneHover_) { doneHover_ = done; Refresh(false); }

        if (p.y < HeaderH()) { SetHover(-1, -1); e.Skip(); return; }
        int opt = -1, act = -1;
        const int idx = RowAt(p, &opt, &act);
        const int actIdx = act >= 0 ? idx : -1;
        if (act >= 0) {
            hoverActIdx_ = idx; hoverAct_ = act;
        } else if (hoverActIdx_ != -1 && hoverAct_ != -1) {
            hoverActIdx_ = -1; hoverAct_ = -1;
        }
        // act 一起传入：SetHover 默认 act=-1 会把上面刚设好的链接行动作清掉，
        // 导致首帧没有悬停下划线（要再动一次鼠标才出现）。
        if (idx != hoverIdx_ || opt != hoverOpt_) SetHover(idx, opt, act);
        else if (actIdx >= 0) Refresh(false);
        e.Skip();
    }

    void OnLeftDown(wxMouseEvent& e) { /* 统一在 Up 处理，避免与输入承接器抢焦点 */ }

    void OnLeftUp(wxMouseEvent& e)
    {
        const wxPoint p = e.GetPosition();
        // 点面板任意处先收起下拉；再点同一项视为切换收起（不重开）。
        const std::string openId = dropId_;
        if (drop_) CloseDrop();

        for (int i = 0; i < kPages; ++i) {
            if (navRects_[static_cast<size_t>(i)].Contains(p)) {
                SetPage(i);
                SetFocus();
                return;
            }
        }
        if (doneRect_.Contains(p)) { CloseWindow(); return; }

        if (p.y >= HeaderH() && MaxScroll() > 0 && p.x >= GetClientSize().x - S(14)) {
            scroll_ = std::clamp(scroll_ + (p.y < HeaderH() + ViewH() / 2 ? -ViewH() : ViewH()),
                                 0, MaxScroll());
            Refresh(false);
            return;
        }

        EndEditIfOutside(p);

        int opt = -1, act = -1;
        const int idx = RowAt(p, &opt, &act);
        if (idx < 0) { SetFocus(); return; }
        Item& it = items_[static_cast<size_t>(idx)];
        focusIdx_ = idx;
        keyFocus_ = false;
        SyncFocusOpt();
        focusAct_ = -1;
        if (it.kind == Item::Kind::Check && it.enabled) {
            const bool on = !it.on;
            it.on = on;
            const int eff = ui_portable::on_settings_control_change(it.id, on);
            ScheduleApply(eff);
            Rebuild();
            SetFocus();
            return;
        }
        if (it.kind == Item::Kind::Radio && opt >= 0) {
            if (opt == it.selected) return;
            const std::string id = it.opts[static_cast<size_t>(opt)].first;
            it.selected = opt;
            const int eff = ui_portable::on_settings_control_change(id, true);
            ScheduleApply(eff);
            Rebuild();
            SetFocus();
            return;
        }
        if (it.kind == Item::Kind::Cycle && it.enabled) {
            // 弹出选项列表直选，替代盲目"点一下切下一个"。
            if (openId != it.id) OpenDrop(idx);
            SetFocus();
            return;
        }
        if (it.kind == Item::Kind::Actions && act >= 0) {
            RunAction(it.opts[static_cast<size_t>(act)].first);
            return;
        }
        if ((it.kind == Item::Kind::Kv || it.kind == Item::Kind::Radio) && act >= 0) {
            RunAction(it.opts[static_cast<size_t>(act)].first);
            return;
        }
        if (it.kind == Item::Kind::Field && it.enabled) {
            wxRect c = it.ctrl; c.y -= scroll_;
            if (c.Contains(p)) BeginEdit(idx, p.x - c.x);
            else BeginEdit(idx, -1);
            return;
        }
        if (it.kind == Item::Kind::Kv) return;
        SetFocus();
    }

    void OnWheel(wxMouseEvent& e)
    {
        CloseDrop();
        if (MaxScroll() <= 0) return;
        const int delta = e.GetWheelRotation();
        const int unit = std::max(1, e.GetWheelDelta());
        const int step = (delta > 0 ? -1 : 1) * S(64) * std::max(1, std::abs(delta / unit));
        const int next = std::clamp(scroll_ + step, 0, MaxScroll());
        if (next != scroll_) {
            scroll_ = next;
            if (!activeId_.empty()) UpdateSinkCaret(true);
            Refresh(false);
        }
    }

    void OnKey(wxKeyEvent& e)
    {
        const int key = e.GetKeyCode();
        if (e.ControlDown() && (key == WXK_TAB || key == WXK_PAGEUP || key == WXK_PAGEDOWN)) {
            const int delta = (key == WXK_PAGEUP || (key == WXK_TAB && e.ShiftDown())) ? -1 : 1;
            SwitchPage(delta);
            return;
        }
        switch (key) {
        case WXK_ESCAPE:
            if (drop_) CloseDrop();
            else CloseWindow();
            return;
        case WXK_PAGEUP: scroll_ = std::clamp(scroll_ - ViewH(), 0, MaxScroll()); Refresh(false); return;
        case WXK_PAGEDOWN: scroll_ = std::clamp(scroll_ + ViewH(), 0, MaxScroll()); Refresh(false); return;
        case WXK_TAB:
            if (!activeId_.empty()) {
                focusIdx_ = FindItem(activeId_);
                EndEdit(false);
                keyFocus_ = true;
            }
            MoveFocus(e.ShiftDown() ? -1 : 1);
            return;
        case WXK_UP:
        case WXK_DOWN:
            if (!activeId_.empty()) { e.Skip(); return; }
            MoveFocus(key == WXK_DOWN ? 1 : -1);
            return;
        case WXK_LEFT:
        case WXK_RIGHT:
            if (!activeId_.empty()) { e.Skip(); return; }
            HandleHorizontal(key == WXK_LEFT ? -1 : 1);
            return;
        case WXK_HOME:
            if (!activeId_.empty()) { e.Skip(); return; }
            FocusEdge(false);
            return;
        case WXK_END:
            if (!activeId_.empty()) { e.Skip(); return; }
            FocusEdge(true);
            return;
        case WXK_SPACE:
        case WXK_RETURN:
        case WXK_NUMPAD_ENTER:
            if (!activeId_.empty()) { e.Skip(); return; }
            if (!keyFocus_ || !IsFocusable(focusIdx_)) {
                keyFocus_ = true;
                if (!IsFocusable(focusIdx_)) focusIdx_ = FirstFocusable();
                SyncFocusOpt();
                if (focusIdx_ >= 0) EnsureVisible(focusIdx_);
                Refresh(false);
            } else {
                ActivateFocus(focusIdx_);
            }
            return;
        default:
            e.Skip();
        }
    }

    // ---------------- 文本编辑 ----------------
    void BeginEdit(int idx, int clickX)
    {
        Item& it = items_[static_cast<size_t>(idx)];
        focusIdx_ = idx;
        keyFocus_ = false;
        focusAct_ = -1;
        activeId_ = it.id;
        activeIdx_ = idx;
        sink_.SetValue(U8(it.value));
        if (clickX < 0) {
            sink_.SetInsertion(static_cast<long>(sink_.Value().length()));
        } else {
            sink_.SetInsertion(CaretFromX(sink_.Value(), clickX));
        }
        const theme::ThemeTokens& t = theme::current();
        // 前景=背景：承接器只保留 1px 的字符切片，自身字形与系统 caret 一并隐藏，
        // 编辑位置由父面板自绘光标表达。
        sink_.Style(Col(t.window_bg), Col(t.window_bg), uikit::FontPx(design_metrics::kFontControl));
        EnsureVisible(idx);
        Refresh(false);
        UpdateSinkCaret(true);
        sink_.Focus();
    }

    long CaretFromX(const wxString& val, int clickX) const
    {
        wxClientDC dc(const_cast<SettingsPanel*>(this));
        uikit::Canvas cv(dc);
        const wxFont f = uikit::FontPx(design_metrics::kFontControl);
        const int x = std::max(0, clickX - S(10));
        long best = 0;
        int bestD = 1 << 30;
        for (long i = 0; i <= static_cast<long>(val.length()); ++i) {
            const int w = cv.Measure(val.Left(static_cast<size_t>(i)), f).x;
            const int d = std::abs(w - x);
            if (d < bestD) { bestD = d; best = i; }
        }
        return best;
    }

    void OnSinkChanged()
    {
        if (activeId_.empty()) return;
        const int idx = FindItem(activeId_);
        if (idx < 0) return;
        Item& it = items_[static_cast<size_t>(idx)];
        it.value = ToU8(sink_.Value());
        const int eff = ui_portable::on_settings_text_change(it.id, it.value);
        if (eff >= 0) ScheduleApply(eff);
        UpdateSinkCaret(true);
        Refresh(false);
    }

    bool OnSinkKey(wxKeyEvent& e)
    {
        const int key = e.GetKeyCode();
        if (key == WXK_TAB && !e.ControlDown() && !e.AltDown()) {
            focusIdx_ = FindItem(activeId_);
            EndEdit(false);
            keyFocus_ = true;
            SyncFocusOpt();
            MoveFocus(e.ShiftDown() ? -1 : 1);
            return true;
        }
        if (key == WXK_RETURN || key == WXK_NUMPAD_ENTER || key == WXK_ESCAPE) {
            focusIdx_ = FindItem(activeId_);
            EndEdit(false);
            SetFocus();
            keyFocus_ = true;
            SyncFocusOpt();
            Refresh(false);
            return true;
        }
        return false;
    }

    void EndEdit(bool rebuild)
    {
        if (activeId_.empty()) return;
        const std::string id = activeId_;
        activeId_.clear();
        activeIdx_ = -1;
        sink_.Hide();
        if (rebuild) Rebuild();
        else {
            // 离开字段：按落盘值回显（非法输入回退，合法值规范化）。
            Rebuild();
        }
        (void)id;
        SetFocus();
    }

    void EndEditIfOutside(const wxPoint& p)
    {
        if (activeId_.empty()) return;
        const int idx = FindItem(activeId_);
        if (idx < 0) { EndEdit(false); return; }
        Item& it = items_[static_cast<size_t>(idx)];
        wxRect c = it.ctrl; c.y -= scroll_;
        if (!c.Contains(p)) EndEdit(false);
    }

    int FindItem(const std::string& id) const
    {
        for (std::size_t i = 0; i < items_.size(); ++i)
            if (items_[i].id == id) return static_cast<int>(i);
        return -1;
    }

    bool IsFocusable(int idx) const
    {
        if (idx < 0 || idx >= static_cast<int>(items_.size())) return false;
        const Item& it = items_[static_cast<size_t>(idx)];
        if (!it.enabled) return false;
        switch (it.kind) {
        case Item::Kind::Check:
        case Item::Kind::Radio:
        case Item::Kind::Cycle:
        case Item::Kind::Field:
            return true;
        case Item::Kind::Kv:
        case Item::Kind::Actions:
            return !it.opts.empty();
        default:
            return false;
        }
    }

    int FirstFocusable() const
    {
        for (int i = 0; i < static_cast<int>(items_.size()); ++i)
            if (IsFocusable(i)) return i;
        return -1;
    }

    int LastFocusable() const
    {
        for (int i = static_cast<int>(items_.size()) - 1; i >= 0; --i)
            if (IsFocusable(i)) return i;
        return -1;
    }

    int NextFocusable(int from, int dir) const
    {
        const int n = static_cast<int>(items_.size());
        if (n == 0) return -1;
        int cur = from;
        if (cur < 0 || cur >= n) cur = dir > 0 ? -1 : n;
        for (int step = 0; step < n; ++step) {
            cur = ((cur + dir) % n + n) % n;
            if (IsFocusable(cur)) return cur;
        }
        return -1;
    }

    void SyncFocusOpt()
    {
        if (!IsFocusable(focusIdx_)) { focusAct_ = -1; return; }
        const Item& it = items_[static_cast<size_t>(focusIdx_)];
        if ((it.kind == Item::Kind::Kv || it.kind == Item::Kind::Actions) && !it.opts.empty()) {
            const int n = static_cast<int>(it.opts.size());
            focusAct_ = std::clamp(focusAct_ < 0 ? 0 : focusAct_, 0, n - 1);
        } else {
            focusAct_ = -1;
        }
    }

    void MoveFocus(int dir)
    {
        if (items_.empty()) return;
        if (!keyFocus_) {
            keyFocus_ = true;
            if (!IsFocusable(focusIdx_)) focusIdx_ = FirstFocusable();
            SyncFocusOpt();
            if (focusIdx_ >= 0) EnsureVisible(focusIdx_);
            Refresh(false);
            return;
        }
        const int nxt = NextFocusable(focusIdx_, dir);
        if (nxt < 0) return;
        focusIdx_ = nxt;
        SyncFocusOpt();
        EnsureVisible(focusIdx_);
        Refresh(false);
    }

    void FocusEdge(bool end)
    {
        const int idx = end ? LastFocusable() : FirstFocusable();
        if (idx < 0) return;
        keyFocus_ = true;
        focusIdx_ = idx;
        SyncFocusOpt();
        EnsureVisible(focusIdx_);
        Refresh(false);
    }

    void SwitchPage(int delta)
    {
        const bool kbd = keyFocus_;
        SetPage((page_ + delta + kPages) % kPages);
        if (kbd) {
            keyFocus_ = true;
            focusIdx_ = FirstFocusable();
            SyncFocusOpt();
            if (focusIdx_ >= 0) EnsureVisible(focusIdx_);
            Refresh(false);
        }
    }

    void SelectRadio(int idx, int sel)
    {
        if (idx < 0 || idx >= static_cast<int>(items_.size())) return;
        const std::string id = items_[static_cast<size_t>(idx)].id;
        Item& it = items_[static_cast<size_t>(idx)];
        if (sel < 0 || sel >= static_cast<int>(it.opts.size()) || sel == it.selected) return;
        it.selected = sel;
        const std::string oid = it.opts[static_cast<size_t>(sel)].first;
        ScheduleApply(ui_portable::on_settings_control_change(oid, true));
        Rebuild();
        keyFocus_ = true;
        focusIdx_ = FindItem(id);
        if (!IsFocusable(focusIdx_)) focusIdx_ = FirstFocusable();
        SyncFocusOpt();
        if (focusIdx_ >= 0) EnsureVisible(focusIdx_);
        Refresh(false);
    }

    void HandleHorizontal(int dir)
    {
        if (!IsFocusable(focusIdx_)) {
            keyFocus_ = true;
            focusIdx_ = FirstFocusable();
            SyncFocusOpt();
            return;
        }
        Item& it = items_[static_cast<size_t>(focusIdx_)];
        if ((it.kind == Item::Kind::Kv || it.kind == Item::Kind::Actions) && !it.opts.empty()) {
            const int n = static_cast<int>(it.opts.size());
            const int cur = std::clamp(focusAct_ < 0 ? 0 : focusAct_, 0, n - 1);
            focusAct_ = ((cur + dir) % n + n) % n;
            Refresh(false);
            return;
        }
        if (it.kind == Item::Kind::Radio && !it.opts.empty()) {
            const int n = static_cast<int>(it.opts.size());
            const int next = ((it.selected + dir) % n + n) % n;
            SelectRadio(focusIdx_, next);
        }
    }

    void ActivateFocus(int idx)
    {
        if (!IsFocusable(idx)) return;
        const std::string id = items_[static_cast<size_t>(idx)].id;
        Item& it = items_[static_cast<size_t>(idx)];
        if (it.kind == Item::Kind::Check) {
            const bool on = !it.on;
            it.on = on;
            const int eff = ui_portable::on_settings_control_change(id, on);
            ScheduleApply(eff);
            Rebuild();
            keyFocus_ = true;
            focusIdx_ = FindItem(id);
            if (!IsFocusable(focusIdx_)) focusIdx_ = FirstFocusable();
            SyncFocusOpt();
            if (focusIdx_ >= 0) EnsureVisible(focusIdx_);
            Refresh(false);
            return;
        }
        if (it.kind == Item::Kind::Radio) {
            if (it.opts.empty()) return;
            SelectRadio(idx, (it.selected + 1) % static_cast<int>(it.opts.size()));
            return;
        }
        if (it.kind == Item::Kind::Cycle) { OpenDrop(idx); return; }
        if (it.kind == Item::Kind::Field) { BeginEdit(idx, -1); return; }
        if (it.kind == Item::Kind::Kv || it.kind == Item::Kind::Actions) {
            if (it.opts.empty()) return;
            const int k = std::clamp(focusAct_ < 0 ? 0 : focusAct_, 0,
                                     static_cast<int>(it.opts.size()) - 1);
            RunAction(it.opts[static_cast<size_t>(k)].first);
            keyFocus_ = true;
            Refresh(false);
        }
    }

    void UpdateSinkCaret(bool force = false)
    {
        if (activeId_.empty()) { sink_.Hide(); return; }
        const int idx = FindItem(activeId_);
        if (idx < 0) return;
        Item& it = items_[static_cast<size_t>(idx)];
        wxRect c = it.ctrl; c.y -= scroll_;
        const wxSize sz = GetClientSize();
        if (c.GetBottom() < HeaderH() || c.y > sz.y) { sink_.Hide(); return; }

        wxClientDC dc(this);
        uikit::Canvas cv(dc);
        const wxFont f = uikit::FontPx(design_metrics::kFontControl);
        const wxString val = U8(it.value);
        const long caret = std::clamp<long>(sink_.InsertionPoint(), 0, val.length());
        const int prefix = cv.Measure(val.Left(static_cast<size_t>(caret)), f).x;
        const int pad = S(10);
        int x = c.x + pad + prefix;
        x = std::clamp(x, c.x + pad, c.x + c.width - S(6));
        const int h = std::max(S(16), cv.Measure(wxT("X"), f).y);
        const int y = c.y + (c.height - h) / 2;
        if (force || sink_.ctrl() == nullptr) {
            const theme::ThemeTokens& t = theme::current();
            sink_.Style(Col(t.window_bg), Col(t.window_bg), f);
        }
        // 承接器落在光标列左侧 1px：自绘光标（x 处）不被这个 1px 子窗盖住。
        sink_.ShowAt(wxRect(std::max(c.x + S(4), x - 1), y, 1, h));
    }

    void EnsureVisible(int idx)
    {
        const Item& it = items_[static_cast<size_t>(idx)];
        const int top = it.rect.y;
        const int bottom = it.rect.GetBottom();
        if (top - scroll_ < HeaderH() + S(8))
            scroll_ = std::max(0, top - HeaderH() - S(16));
        else if (bottom - scroll_ > GetClientSize().y - S(12))
            scroll_ = std::min(MaxScroll(), bottom - GetClientSize().y + S(16));
        Refresh(false);
    }

    // ---------------- 动作 ----------------
    void ScheduleApply(int effect)
    {
        pending_ = true;
        pendingEffect_ |= effect;
        if (timer_) timer_->StartOnce(kApplyDelayMs);
    }

    void CloseWindow() { settings_win::close(); }

    static bool EndsWith(const std::string& s, const char* suf)
    {
        const std::string t(suf);
        return s.size() >= t.size() && s.compare(s.size() - t.size(), t.size(), t) == 0;
    }

    void RunAction(const std::string& action)
    {
        wxWindow* parent = wxGetTopLevelParent(this);
        if (action == "font") {
            ui_portable::show_font_dialog();
            Rebuild();
        } else if (action == "customtheme") {
            ui_portable::show_custom_theme_dialog();
            Rebuild();
        } else if (action == "bgimage") {
            wxFileDialog dlg(parent,
                U8(Tr("dlg.prefs.bg_image", "背景图片")), wxEmptyString, wxEmptyString,
                U8(Tr("dlg.filter.image",
                      "图片文件 (*.png;*.jpg;*.jpeg;*.bmp;*.gif)|*.png;*.jpg;*.jpeg;*.bmp;*.gif|所有文件 (*.*)|*.*")),
                wxFD_OPEN | wxFD_FILE_MUST_EXIST);
            if (dlg.ShowModal() != wxID_OK) return;
            ui_portable::on_settings_bg_image(std::string(dlg.GetPath().utf8_str()));
            ScheduleApply(0);
            Rebuild();
        } else if (action == "bgclear") {
            ui_portable::on_settings_bg_image(std::string());
            ScheduleApply(0);
            Rebuild();
        } else if (action == "datadir") {
            wxDirDialog dlg(parent, U8(Tr("dlg.prefs.data_dir", "自定义数据位置")),
                            wxEmptyString, wxDD_DEFAULT_STYLE | wxDD_DIR_MUST_EXIST);
            if (dlg.ShowModal() != wxID_OK) return;
            ui_portable::on_settings_data_dir(std::string(dlg.GetPath().utf8_str()));
            ScheduleApply(0);
            Rebuild();
        } else if (action == "opendata") {
            ui_portable::open_data_dir();
        } else if (action == "advanced") {
            ui_portable::open_advanced_settings();
        } else if (action == "keysreset") {
            ui_portable::on_settings_reset_keys();
            Rebuild();
        } else if (action == "keyhelp") {
            ui_portable::show_shortcut_help_dialog();
        }
    }

    // ---------------- 状态 ----------------
    int page_ = 0;
    std::vector<Item> items_;
    std::vector<wxRect> cards_;
    std::vector<wxRect> navRects_;
    wxRect doneRect_;
    int contentH_ = 0;
    int scroll_ = 0;

    std::string activeId_;
    int activeIdx_ = -1;
    uikit::TextSink sink_;
    uikit::CaretBlink caret_;   // 活动字段自绘光标闪烁
    wxString caretKey_;         // 活动字段/值/插入点快照

    int hoverIdx_ = -1, hoverOpt_ = -1;
    int hoverActIdx_ = -1, hoverAct_ = -1;
    int hoverNav_ = -1;
    bool doneHover_ = false;

    bool keyFocus_ = false;
    int focusIdx_ = -1;
    int focusAct_ = -1;

    bool pending_ = false;
    int pendingEffect_ = 0;   // ui_portable::kSetEffect* 位掩码
    bool deferredTheme_ = false;   // 主题提交推迟到设置窗关闭
    wxTimer* timer_ = nullptr;

public:
    ~SettingsPanel() override
    {
        if (timer_) {
            timer_->Stop();
            delete timer_;
            timer_ = nullptr;
        }
    }

private:

    DropMenu* drop_ = nullptr;
    std::string dropId_;
};

wxFrame*   g_win   = nullptr;
SettingsPanel* g_panel = nullptr;
int        g_theme_sub = 0;

void unsubscribe_theme()
{
    if (g_theme_sub) { theme_mgr::unsubscribe(g_theme_sub); g_theme_sub = 0; }
}

void do_close()
{
    if (!g_win) return;
    unsubscribe_theme();
    if (g_panel) g_panel->FlushPending(true);
    wxFrame* w = g_win;
    g_win = nullptr;
    g_panel = nullptr;
    w->Destroy();
}

} // namespace

void open(int page)
{
    if (g_win) {
        if (g_panel) g_panel->SetPage(page);
        g_win->Raise();
        return;
    }

    wxWindow* parent = wxTheApp ? wxTheApp->GetTopWindow() : nullptr;
    const std::string title = Tr("dlg.prefs.title", "偏好设置");
    g_win = new wxFrame(parent, wxID_ANY, U8(title), wxDefaultPosition,
                        wxDefaultSize, wxDEFAULT_FRAME_STYLE);
    uikit::ApplyAppIcon(g_win);
    g_win->SetSize(g_win->FromDIP(wxSize(880, 700)));
    g_panel = new SettingsPanel(g_win, page);
    auto* sizer = new wxBoxSizer(wxVERTICAL);
    sizer->Add(g_panel, 1, wxEXPAND);
    g_win->SetSizer(sizer);
    g_win->Layout();

    g_theme_sub = theme_mgr::subscribe([] {
        if (g_panel) g_panel->Rebuild();
    });
    g_win->Bind(wxEVT_CLOSE_WINDOW, [](wxCloseEvent& e) {
        unsubscribe_theme();
        if (g_panel) g_panel->FlushPending(true);
        g_panel = nullptr;
        g_win = nullptr;
        e.Skip();
    });
    g_win->Centre();
    g_win->Show();
    g_panel->SetFocus();
}

void close() { do_close(); }

bool is_open() { return g_win != nullptr; }

bool render_page_png(const std::string& path_utf8, int scroll_y, int page,
                     const std::string& drop_id)
{
    const wxSize sz(880, 700);
    wxFrame frame(nullptr, wxID_ANY, wxT("dump"), wxDefaultPosition, sz);
    frame.Hide();
    SettingsPanel panel(&frame, page);
    panel.SetSize(sz);
    panel.Rebuild();

    // 位图按**设备像素**分配（DIP × 界面倍率）并让 DC 按同一倍率绘制：面板内容是按
    // 倍率上屏的，早先按 DIP 分配 + 1:1 绘制会让 100%/125% 导出逐字节相同——
    // 任何 DPI 相关的视觉回归都不可能被这条导出通道抓到。
    // 24 位：GDI 文本绘制不写 alpha，32 位位图存 PNG 后文字会被透明通道吞掉。
    const double scale = plat::ui_scale_factor();
    const int pw = static_cast<int>(std::ceil(sz.x * scale));
    const int ph = static_cast<int>(std::ceil(sz.y * scale));
    wxBitmap bmp(pw, ph, 24);
    if (!drop_id.empty()) panel.OpenDropForTest(drop_id);
    {
        wxMemoryDC mdc(bmp);
        mdc.SetContentScale(scale);
        panel.RenderForDump(mdc, scroll_y);
    }
    wxImage img = bmp.ConvertToImage();
    return img.IsOk() && img.SaveFile(U8(path_utf8), wxBITMAP_TYPE_PNG);
}

} // namespace settings_win
