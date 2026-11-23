// ============================================================================
// E3 可移植命令层实现：语义 =「改状态 + 落盘 + Ui 通知」。零 windows.h。
// 菜单勾选（Check/EnableItem）留在壳侧 HandleCommand 各 case —— 勾选状态
// 一律取自 g_cfg，命令执行后由壳逐项刷新。
// 行为对齐：各命令的落盘/不落盘、定时器启停均与原 wx_shell case 体逐条一致。
// ============================================================================

#include "Commands.h"
#include <algorithm>
#include "Theme.h"
#include "RenderHost.h"
#include "Lang.h"

namespace cmds {

static Ui s_ui;

void set_ui(Ui u) { s_ui = std::move(u); }

void night_bg_sync()
{
    g_cfg.background_color = g_cfg.night_mode
        ? Color4F{ 0.118f, 0.118f, 0.118f, 1.0f }   // #1e1e1e
        : g_cfg.default_background_color;
}

namespace {

// 布排版开关通用收尾：全局 CSS 重取 + 落盘 + 全文重排
void after_layout_toggle()
{
    if (s_ui.rebuild_global_css) s_ui.rebuild_global_css();
    g_cfg.save_global();
    if (s_ui.doc_reload) s_ui.doc_reload();
}

} // namespace

bool execute(Cmd c)
{
    switch (c)
    {
    // ---------- 主题 / 夜间（C2） ----------
    case Cmd::NightMode:
        // 夜间模式 = dark 主题的快捷开关（与主题子菜单互为同源）
        theme::apply(theme::id() == theme::DARK ? theme::LIGHT : theme::DARK);
        night_bg_sync();
        g_cfg.save_global();
        if (s_ui.after_theme_change) s_ui.after_theme_change(false);
        return true;

    case Cmd::ThemeLight:
    case Cmd::ThemeSepia:
    case Cmd::ThemeDark:
    case Cmd::ThemeGreen:
    case Cmd::ThemeContrast: {
        // token 刷新 + 全量重绘 + 持久化
        const int preset = (int)c - (int)Cmd::ThemeLight + theme::LIGHT;
        theme::apply(preset);
        night_bg_sync();
        g_cfg.save_global();
        if (s_ui.after_theme_change) s_ui.after_theme_change(true);
        return true;
    }

    // ---------- 显示/漫画 ----------
    case Cmd::ComicRtl:      g_cfg.comic_rtl = !g_cfg.comic_rtl;        g_cfg.save_global(); return true;
    case Cmd::ComicFitWidth: g_cfg.comic_fit_width = !g_cfg.comic_fit_width; g_cfg.save_global(); return true;

    case Cmd::ViewPaged:
        g_cfg.page_mode = g_cfg.page_mode ? 0 : 1;
        g_cfg.save_global();
        if (s_ui.doc_reload) s_ui.doc_reload();
        if (s_ui.refresh_doc_view) s_ui.refresh_doc_view();
        return true;

    // ---------- 内容开关（落盘与否与原 case 体一致） ----------
    case Cmd::ToggleCss:
        g_cfg.enableCSS = !g_cfg.enableCSS;
        if (s_ui.doc_reload) s_ui.doc_reload();
        return true;
    case Cmd::ToggleJs:
        g_cfg.enableJS = !g_cfg.enableJS;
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
    case Cmd::ToggleFrameRate:
        g_cfg.displayFrameRate = !g_cfg.displayFrameRate;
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
    case Cmd::NavBack:
        if (s_ui.doc_nav_back) s_ui.doc_nav_back();
        return true;
    case Cmd::Reload:
        reload();   // RenderHost 命令面
        return true;

    // ---------- 排版微调（RenderHost 命令面直通） ----------
    case Cmd::FontBigger:       font_size_step(+1.0f);   return true;
    case Cmd::FontSmaller:      font_size_step(-1.0f);   return true;
    case Cmd::FontReset:        font_size_reset();       return true;
    case Cmd::LineHeightUp:     line_height_step(+0.1f); return true;
    case Cmd::LineHeightDown:   line_height_step(-0.1f); return true;
    case Cmd::LineHeightReset:  line_height_reset();     return true;
    case Cmd::WidthBigger:      doc_width_step(+50.0f);  return true;
    case Cmd::WidthSmaller:     doc_width_step(-50.0f);  return true;
    case Cmd::WidthReset:       doc_width_reset();       return true;
    case Cmd::ZoomBigger:       zoom_step(+0.1f);        return true;
    case Cmd::ZoomSmaller:      zoom_step(-0.1f);        return true;
    case Cmd::ZoomReset:        zoom_reset();            return true;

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
        g_cfg.enableScrollAnimation = false;
        if (s_ui.sync_menu_state) s_ui.sync_menu_state();
        if (s_ui.layout_host) s_ui.layout_host();
        if (s_ui.doc_reload) s_ui.doc_reload();
        return true;

    default:
        return false;
    }

    // 语言族公共尾（break 落到这里）
    g_cfg.save_global();
    lang::set_preferred(g_cfg.ui_lang == 1 ? "zh-CN" : (g_cfg.ui_lang == 2 ? "en-US" : ""));
    lang::reload();
    if (s_ui.rebuild_menus) s_ui.rebuild_menus();
    if (s_ui.sync_menu_state) s_ui.sync_menu_state();
    if (s_ui.homepage_rebuild) s_ui.homepage_rebuild();
    return true;
}

} // namespace cmds
