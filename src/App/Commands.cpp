// ============================================================================
// E3 可移植命令层实现：语义 =「改状态 + 落盘 + Ui 通知」。零 Win32 系统头。
// 菜单勾选（Check/EnableItem）留在壳侧 HandleCommand 各 case —— 勾选状态
// 一律取自 g_cfg，命令执行后由壳逐项刷新。
// 行为对齐：各命令的落盘/不落盘、定时器启停均与原 wx_shell case 体逐条一致。
// ============================================================================

#include "Commands.h"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include "../Core/Theme.h"
#include "AppTheme.h"       // 阶段B：主题应用（Core token + 配置镜像回写）
#include "HostContract.h"   // B2：命令面经中性宿主契约（host::*），不直连平台宿主
#include "../Core/Lang.h"

namespace cmds {

static Ui s_ui;

void set_ui(Ui u) { s_ui = std::move(u); }

namespace {

// 布排版开关通用收尾：全局 CSS 重取 + 落盘 + 全文重排
void after_layout_toggle()
{
    if (s_ui.rebuild_global_css) s_ui.rebuild_global_css();
    g_cfg.save_global();
    // SIMP-29：先发布状态根（掩码决定要清哪些缓存），再重排。
    if (s_ui.read_state_commit) s_ui.read_state_commit();
    if (s_ui.doc_reload) s_ui.doc_reload();
}

} // namespace

bool execute_impl(Cmd c)
{
    switch (c)
    {
    // ---------- 主题 / 夜间（C2） ----------
    case Cmd::NightMode:
        // 夜间模式 = dark 主题的快捷开关（与主题子菜单互为同源）
        app_theme::apply_preset(theme::id() == theme::DARK ? theme::LIGHT : theme::DARK);
        g_cfg.save_global();
        if (s_ui.after_theme_change) s_ui.after_theme_change();
        return true;

    case Cmd::ThemeLight:
    case Cmd::ThemeSepia:
    case Cmd::ThemeDark:
    case Cmd::ThemeGreen:
    case Cmd::ThemeContrast: {
        // token 刷新 + 全量重绘 + 持久化
        const int preset = (int)c - (int)Cmd::ThemeLight + theme::LIGHT;
        app_theme::apply_preset(preset);
        g_cfg.save_global();
        if (s_ui.after_theme_change) s_ui.after_theme_change();
        return true;
    }

    case Cmd::ThemeCycle: {
        // 设计系统 v2 裁决：三套主题循环（Paper → Sepia → Ink → Paper）。
        // 顺序按 spec §1 表：LIGHT / SEPIA / DARK；其它预设（护眼绿/高对比）落到 Paper 起步。
        int next = theme::LIGHT;
        switch (theme::id()) {
        case theme::LIGHT: next = theme::SEPIA; break;
        case theme::SEPIA: next = theme::DARK; break;
        default:           next = theme::LIGHT; break;
        }
        g_cfg.theme_mode = 0;          // 手动切入点：循环后不再跟随系统
        app_theme::apply_preset(next);
        g_cfg.save_global();
        if (s_ui.after_theme_change) s_ui.after_theme_change();
        return true;
    }

    // ---------- 显示/漫画 ----------
    case Cmd::ComicRtl:      g_cfg.comic_rtl = !g_cfg.comic_rtl;        g_cfg.save_global(); return true;
    case Cmd::ComicFitWidth: g_cfg.comic_fit_width = !g_cfg.comic_fit_width; g_cfg.save_global(); return true;

    case Cmd::ViewPaged: {
        // 分页设计 B：旧 Ctrl+P 勾选与新 continuous 键同源，避免两轴漂移。
        const bool target = !g_cfg.reading_continuous;
        host::set_continuous(target);
        g_cfg.reading_continuous = target;   // 宿主未注册槽位时仍同步镜像
        g_cfg.page_mode = target ? 0 : 1;
        g_cfg.save_global();
        if (s_ui.doc_reload) s_ui.doc_reload();
        if (s_ui.refresh_doc_view) s_ui.refresh_doc_view();
        return true;
    }

    // ---------- 分页设计 A1：页布局四模式（宿主 setter 负责派生/落盘/重排） ----------
    case Cmd::LayoutSingle:   host::set_layout_mode(0); return true;
    case Cmd::LayoutFacing:   host::set_layout_mode(1); return true;
    case Cmd::LayoutBookView: host::set_layout_mode(2); return true;
    case Cmd::LayoutComic:    host::set_layout_mode(3); return true;
    // 分页设计 B：连续显示 = 布尔轴翻转（四模式不变，单选组互不干扰）。
    case Cmd::ViewContinuous: host::set_continuous(!g_cfg.reading_continuous); return true;

    // ---------- 内容开关（落盘与否与原 case 体一致） ----------
    case Cmd::ToggleCss:
        g_cfg.enableCSS = !g_cfg.enableCSS;
        if (s_ui.doc_reload) s_ui.doc_reload();
        return true;
    case Cmd::ToggleGlobalCss:
        g_cfg.enableGlobalCSS = !g_cfg.enableGlobalCSS;
        if (s_ui.rebuild_global_css) s_ui.rebuild_global_css();
        if (s_ui.doc_reload) s_ui.doc_reload();
        return true;
    case Cmd::ToggleEpubFonts:
        g_cfg.enableEPUBFonts = !g_cfg.enableEPUBFonts;
        if (s_ui.font_cache_refresh) s_ui.font_cache_refresh();
        if (s_ui.doc_reload) s_ui.doc_reload();
        return true;
    case Cmd::ToggleHoverPreview: g_cfg.enableHoverPreview = !g_cfg.enableHoverPreview; return true;
    case Cmd::ToggleClickPreview: g_cfg.enableClickPreview = !g_cfg.enableClickPreview; return true;
    case Cmd::ToggleCustomFont:
        g_cfg.enableCustomFont = !g_cfg.enableCustomFont;
        if (s_ui.enable_choose_font) s_ui.enable_choose_font(g_cfg.enableCustomFont);
        if (s_ui.doc_reload) s_ui.doc_reload();
        return true;
    case Cmd::ToggleScrollAnimation:
        g_cfg.enableScrollAnimation = !g_cfg.enableScrollAnimation;
        if (s_ui.scroll_timer) s_ui.scroll_timer(false);   // 停表（原 timeKillEvent）
        g_cfg.save_global();
        return true;

    // ---------- 面板 ----------
    case Cmd::ToggleToc:        g_cfg.displayTOC = !g_cfg.displayTOC;          if (s_ui.layout_host) s_ui.layout_host(); return true;
    case Cmd::ToggleScrollbar:  g_cfg.displayScrollBar = !g_cfg.displayScrollBar; if (s_ui.layout_host) s_ui.layout_host(); return true;
    case Cmd::ToggleStatusBar:  g_cfg.displayStatusBar = !g_cfg.displayStatusBar; if (s_ui.layout_host) s_ui.layout_host(); return true;
    case Cmd::ToggleMenuBar:
        g_cfg.displayMenuBar = !g_cfg.displayMenuBar;
        if (s_ui.show_menubar) s_ui.show_menubar(g_cfg.displayMenuBar);
        g_cfg.save_global();
        return true;
    case Cmd::ToggleFullScreen:
        // chrome 侧（全屏期间不显示菜单栏/状态栏、退出按用户设置复原）由壳层实现，
        // 命令层只转发，不在这里碰 g_cfg——全屏是瞬时态，不该进设置。
        if (s_ui.toggle_fullscreen) s_ui.toggle_fullscreen();
        return true;
    case Cmd::ToggleFrameRate:
        g_cfg.displayFrameRate = !g_cfg.displayFrameRate;
        g_cfg.save_global();
        if (s_ui.framerate_timer) s_ui.framerate_timer(g_cfg.displayFrameRate);
        return true;

    // ---------- D7 排版 ----------
    case Cmd::LayoutParaSpace:
        g_cfg.paragraph_spacing_px = g_cfg.paragraph_spacing_px > 0 ? 0 : 12;
        after_layout_toggle();
        return true;
    case Cmd::LayoutIndent:
        g_cfg.first_line_indent_em = g_cfg.first_line_indent_em > 0 ? 0 : 2.0f;
        after_layout_toggle();
        return true;
    case Cmd::LayoutJustify:
        g_cfg.text_align_justify = !g_cfg.text_align_justify;
        after_layout_toggle();
        return true;
    case Cmd::LayoutOverride:
        g_cfg.body_font_override = !g_cfg.body_font_override;        // M4：正文字号覆盖
        after_layout_toggle();
        return true;
    case Cmd::LayoutOverrideFont:
        g_cfg.body_font_family_override = !g_cfg.body_font_family_override; // M4：正文字体覆盖
        after_layout_toggle();
        return true;

    // ---------- 自动滚屏 / 导航 ----------
    case Cmd::AutoscrollToggle:
        g_cfg.autoscroll_px = g_cfg.autoscroll_px > 0 ? 0 : 200;     // D6：保留速度值
        g_cfg.save_global();
        if (g_cfg.autoscroll_px > 0 && s_ui.scroll_timer) s_ui.scroll_timer(true);
        return true;
    case Cmd::AutoscrollFaster:
        g_cfg.autoscroll_px = std::min(g_cfg.autoscroll_px + 100, 3000);
        if (g_cfg.autoscroll_px == 0) g_cfg.autoscroll_px = 100;
        g_cfg.save_global();
        return true;
    case Cmd::AutoscrollSlower:
        g_cfg.autoscroll_px = std::max(g_cfg.autoscroll_px - 100, 0);
        g_cfg.save_global();
        return true;
    case Cmd::AutoscrollPause:
        // 运行态暂停/恢复：速度值 g_cfg.autoscroll_px 保持不变，由壳层 Ui 钩子
        // 切换宿主控制器 manualPaused；未注册钩子的平台按空操作跳过。
        if (s_ui.autoscroll_pause_toggle) s_ui.autoscroll_pause_toggle();
        return true;
    case Cmd::NavBack:
        if (s_ui.doc_nav_back) s_ui.doc_nav_back();
        return true;
    case Cmd::Reload:
        host::reload();   // 宿主契约命令面
        return true;

    // ---------- 排版微调（宿主契约命令面直通） ----------
    case Cmd::FontBigger:       host::font_size_step(+1.0f);   return true;
    case Cmd::FontSmaller:      host::font_size_step(-1.0f);   return true;
    case Cmd::FontReset:        host::font_size_reset();       return true;
    case Cmd::LineHeightUp:     host::line_height_step(+0.1f); return true;
    case Cmd::LineHeightDown:   host::line_height_step(-0.1f); return true;
    case Cmd::LineHeightReset:  host::line_height_reset();     return true;
    // 行距三档按整数 DIP 落地（16 px 字号）：紧凑 24 / 标准 27 / 宽松 30。
    // 存的是倍数，渲染时取整到设备像素（reading::build_typography_css）。
    case Cmd::LineSpacingCompact: host::line_spacing_preset(1.50f);  return true;
    case Cmd::LineSpacingNormal:  host::line_spacing_preset(1.70f);  return true;
    case Cmd::LineSpacingLoose:   host::line_spacing_preset(1.875f); return true;
    case Cmd::PageMarginNarrow:   host::page_margin_preset(8);      return true;
    case Cmd::PageMarginMedium:   host::page_margin_preset(16);     return true;
    case Cmd::PageMarginWide:     host::page_margin_preset(28);     return true;
    case Cmd::WidthBigger:      host::doc_width_step(+50.0f);  return true;
    case Cmd::WidthSmaller:     host::doc_width_step(-50.0f);  return true;
    case Cmd::WidthReset:       host::doc_width_reset();       return true;
    case Cmd::ZoomBigger:       host::zoom_step(+0.1f);        return true;
    case Cmd::ZoomSmaller:      host::zoom_step(-0.1f);        return true;
    case Cmd::ZoomReset:        host::zoom_reset();            return true;

    // ---------- 背景预设 ----------
    case Cmd::BackgroundDefault:
        g_cfg.background_color = g_cfg.default_background_color;
        if (s_ui.doc_reload) s_ui.doc_reload();
        return true;
    case Cmd::BackgroundBeige:
        g_cfg.background_color = Color4F{ 246.0f / 255.0f, 243.0f / 255.0f, 233.0f / 255.0f, 1.0f };
        if (s_ui.doc_reload) s_ui.doc_reload();
        return true;

    // ---------- 语言（即时生效；壳补菜单重建后的提示框） ----------
    case Cmd::LangAuto: g_cfg.ui_lang = 0; break;
    case Cmd::LangZh:   g_cfg.ui_lang = 1; break;
    case Cmd::LangEn:   g_cfg.ui_lang = 2; break;

    // ---------- 恢复默认（与原 ResetAll 逐项一致；不落盘，同原行为） ----------
    case Cmd::ResetAll:
        if (s_ui.view_reset_zoom) s_ui.view_reset_zoom();
        g_cfg.font_name = g_cfg.default_font_name;
        g_cfg.font_size = g_cfg.default_font_size;
        g_cfg.document_width = g_cfg.default_document_width;
        g_cfg.line_height = g_cfg.default_line_height;
        g_cfg.background_color = g_cfg.default_background_color;
        g_cfg.displayFrameRate = true;
        g_cfg.displayScrollBar = true;
        g_cfg.displayStatusBar = true;
        g_cfg.displayTOC = true;
        g_cfg.enableClickPreview = true;
        g_cfg.enableCSS = true;
        g_cfg.enableCustomFont = false;
        g_cfg.enableEPUBFonts = true;
        g_cfg.enableFontRealtimePreview = true;
        g_cfg.enableGlobalCSS = true;
        g_cfg.enableHoverPreview = true;
        g_cfg.enableScrollAnimation = true;   // P1-b（审阅第 2 轮）：与结构体默认/AppSettings.cpp:466 缺键兜底同源
        if (s_ui.sync_menu_state) s_ui.sync_menu_state();
        if (s_ui.layout_host) s_ui.layout_host();
        if (s_ui.doc_reload) s_ui.doc_reload();
        return true;

    default:
        return false;
    }

    // 语言族公共尾（break 落到这里）
    g_cfg.save_global();
    lang::set_preferred(g_cfg.ui_lang == 1 ? lang::kZhCN : (g_cfg.ui_lang == 2 ? lang::kEnUS : ""));
    lang::reload();
    if (s_ui.rebuild_menus) s_ui.rebuild_menus();
    if (s_ui.sync_menu_state) s_ui.sync_menu_state();
    if (s_ui.homepage_rebuild) s_ui.homepage_rebuild();
    return true;
}

// 统一出口：任何入口（菜单 / 命令面板 / 画布右键 / 快捷键 / 测试钩子）派发命令后都
// 同步一次菜单勾选态，避免只有菜单路径刷新、其余路径勾选状态滞留。
bool execute(Cmd c)
{
    const bool ok = execute_impl(c);
    if (s_ui.sync_menu_state) s_ui.sync_menu_state();
    return ok;
}

void sync_menu_state()
{
    if (s_ui.sync_menu_state) s_ui.sync_menu_state();
}

} // namespace cmds

namespace cmds {
namespace keyparse {

// 名字 → 中性键码（大小写不敏感；单字符直接 ASCII）
int key_by_name(std::string t)
{
    for (auto& ch : t) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (t.size() == 1)
    {
        const char c = t[0];
        if (c >= 'a' && c <= 'z') return c - 'a' + 'A';
        if ((c >= '0' && c <= '9') || c == '=' || c == ',' || c == '+' ||
            c == '-' || c == '.' || c == '/' || c == '\'' || c == '[' || c == ']')
            return static_cast<unsigned char>(c);
    }
    if (t.size() == 2 && t[0] == 'f' && t[1] >= '1' && t[1] <= '9')
        return Key_F1 + (t[1] - '1');                     // F1..F9
    if (t.size() == 3 && t[0] == 'f' && t[1] == '1' && t[2] >= '0' && t[2] <= '2')
        return Key_F1 + 9 + (t[2] - '0');                 // F10..F12
    struct KV { const char* n; int k; };
    static const KV table[] = {
        { "left", Key_Left }, { "right", Key_Right }, { "up", Key_Up }, { "down", Key_Down },
        { "tab", Key_Tab }, { "backspace", Key_Backspace }, { "bksp", Key_Backspace },
        { "enter", Key_Return }, { "return", Key_Return },
        { "esc", Key_Escape }, { "escape", Key_Escape },
        { "space", 32 }, { "home", Key_Home }, { "end", Key_End },
        { "pgup", Key_PageUp }, { "pageup", Key_PageUp },
        { "pgdn", Key_PageDown }, { "pagedown", Key_PageDown },
        { "ins", Key_Insert }, { "insert", Key_Insert },
        { "del", Key_Delete }, { "delete", Key_Delete },
        { "add", Key_Add }, { "plus", Key_Add },
        { "subtract", Key_Subtract }, { "minus", Key_Subtract },
        { "numpadadd", Key_NumpadAdd }, { "numpadsubtract", Key_NumpadSubtract },
        { "comma", ',' },
    };
    for (const auto& kv : table)
        if (t == kv.n) return kv.k;
    return Key_None;
}

const char* name_by_key(int k)
{
    switch (k)
    {
    case Key_Backspace: return "Backspace";
    case Key_Tab: return "Tab";
    case Key_Return: return "Enter";
    case Key_Escape: return "Esc";
    case Key_Home: return "Home";
    case Key_End: return "End";
    case Key_PageUp: return "PgUp";
    case Key_PageDown: return "PgDn";
    case Key_Left: return "Left";
    case Key_Right: return "Right";
    case Key_Up: return "Up";
    case Key_Down: return "Down";
    case Key_Insert: return "Ins";
    case Key_Delete: return "Del";
    case Key_Add: return "Add";
    case Key_Subtract: return "Subtract";
    case Key_NumpadAdd: return "NumpadAdd";
    case Key_NumpadSubtract: return "NumpadSubtract";
    default: break;
    }
    static char buf[8];
    if (k >= Key_F1 && k <= Key_F12) {
        std::snprintf(buf, sizeof(buf), "F%d", k - Key_F1 + 1);
        return buf;
    }
    if (k > 0x20 && k < 0x80) {
        buf[0] = static_cast<char>(k); buf[1] = '\0';
        return buf;
    }
    return "";
}

std::string trim(const std::string& s)
{
    size_t b = s.find_first_not_of(" \t");
    if (b == std::string::npos) return "";
    size_t e = s.find_last_not_of(" \t");
    return s.substr(b, e - b + 1);
}

} // namespace keyparse

bool parse_gestures(const std::string& s, std::vector<KeyGesture>& out, std::string* err)
{
    out.clear();
    std::string bad;
    size_t pos = 0;
    while (pos < s.size() || pos == 0)
    {
        if (pos >= s.size()) break;
        const size_t semi = s.find(';', pos);
        const std::string part = keyparse::trim(s.substr(pos,
            (semi == std::string::npos ? s.size() : semi) - pos));
        pos = (semi == std::string::npos) ? s.size() : semi + 1;
        if (part.empty()) continue;

        KeyGesture g;
        bool ok = true;
        size_t p = 0;
        bool last = false;
        while (!last)
        {
            const size_t plus = part.find('+', p);
            last = (plus == std::string::npos);
            const std::string tok = keyparse::trim(part.substr(p,
                (last ? part.size() : plus) - p));
            p = plus + 1;
            if (tok.empty()) { ok = false; break; }
            std::string lo = tok;
            for (auto& ch : lo) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            if      (lo == "ctrl" || lo == "control") g.ctrl = true;
            else if (lo == "shift")                   g.shift = true;
            else if (lo == "alt" || lo == "option")   g.alt = true;
            else { g.key = keyparse::key_by_name(tok); if (!g.key) ok = false; break; }
        }
        if (!ok || !g.key) { bad += part; bad += ';'; continue; }
        out.push_back(g);
    }
    if (err) *err = bad;
    return !out.empty();
}

std::string gestures_to_string(const std::vector<KeyGesture>& gs)
{
    std::string s;
    for (const auto& g : gs)
    {
        if (!s.empty()) s += ';';
        if (g.ctrl)  s += "Ctrl+";
        if (g.shift) s += "Shift+";
        if (g.alt)   s += "Alt+";
        s += keyparse::name_by_key(g.key);
    }
    return s;
}

} // namespace cmds
