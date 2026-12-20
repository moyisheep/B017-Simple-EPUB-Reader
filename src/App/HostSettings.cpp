// HostSettings.cpp —— 从 HostContract.cpp 拆出的设置/主题/状态栏管理。
// 改设置页逻辑时只重编本文件，不重编 HostContract 的渲染/滚动/开书管线。
#include "HostInternal.h"

#include <wx/app.h>
#include <wx/utils.h>

#include <algorithm>
#include <cstdlib>
#include <set>
#include <string>
#include <vector>

#include "AppTheme.h"
#include "ThemeManager.h"
#include "Commands.h"
#include "../Core/Lang.h"
#include "../Core/Theme.h"
#include "../Core/CustomTheme.h"
#include "../Core/SystemAppearance.h"

namespace ui_portable {

// ---- 布局/刷新 ----

void layout_host() {
    apply_toc_visibility();
    if (g_host.tabs && g_host.tabs->GetParent())
        g_host.tabs->GetParent()->Layout();
    if (g_host.splitter) g_host.splitter->Layout();
    render_current_chapter();
}

void refresh_view() {
    if (g_host.canvas) g_host.canvas->Refresh(false);
}

// ---- 状态栏 ----

static const char* const kStatusV2Keys[] = {
    "page", "current", "progress", "frame_rate", "render_speed", "time", "font_size",
    "line_height", "doc_width", "zoom", "format", "encoding" };

bool statusbar_any_field_visible()
{
    for (const char* k : kStatusV2Keys)
        if (g_cfg.status_item_visible(k)) return true;
    return false;
}

void apply_status_theme()
{
    if (!g_host.statusRow) return;
    g_host.statusRow->ApplyTheme();
}

void apply_status_visibility()
{
    if (!g_host.statusRow) return;
    const bool show = g_cfg.displayStatusBar && statusbar_any_field_visible();
    g_host.statusRow->Show(show);
    if (auto* par = g_host.statusRow->GetParent()) par->Layout();
}

// ---- 主题 ----

void apply_panel_theme() {
    const theme::ThemeTokens& tk = theme::current();
    if (g_host.toc) g_host.toc->ApplyTheme();
    if (g_host.canvasWrap) {
        g_host.canvasWrap->SetBackgroundColour(rgba8(tk.window_bg));
        g_host.canvasWrap->Refresh(false);
    }
}

void apply_theme_and_relayout() {
    obs::crumb("theme", "id=" + std::to_string(g_cfg.theme_id));
    theme_mgr::notify();
    invalidate_base_frame();
    unit_raster_invalidate();
    g_host.bands[0].valid = false;
    g_host.bands[1].valid = false;
    prelayout_clear_unadopted();
    render_current_chapter();
}

void commit_theme_change()
{
    if (g_host.themeChanged) g_host.themeChanged();
    apply_theme_and_relayout();
}

// ---- 设置页控件变更 ----

int on_settings_control_change(const std::string& id, bool on)
{
    int eff = 0;   // 落盘改由设置页按批统一提交，这里只写回 g_cfg + 即时动作

    if (id == "theme_light" || id == "theme_sepia" || id == "theme_dark" ||
        id == "theme_green" || id == "theme_contrast") {
        if (!on) return 0;
        int preset = theme::LIGHT;
        if (id == "theme_sepia") preset = theme::SEPIA;
        else if (id == "theme_dark") preset = theme::DARK;
        else if (id == "theme_green") preset = theme::GREEN;
        else if (id == "theme_contrast") preset = theme::CONTRAST;
        g_cfg.theme_mode = 0;
        app_theme::apply_preset(preset);
        eff |= kSetEffectTheme;
    } else if (id == "lang_auto" || id == "lang_zh" || id == "lang_en") {
        if (!on) return 0;
        g_cfg.ui_lang = (id == "lang_zh") ? 1 : (id == "lang_en") ? 2 : 0;
        lang::set_preferred(g_cfg.ui_lang == 1 ? lang::kZhCN
                            : (g_cfg.ui_lang == 2 ? lang::kEnUS : ""));
        lang::reload();
    } else if (id == "displayTOC") {
        g_cfg.displayTOC = on;
        apply_toc_visibility();
    } else if (id == "displayStatusBar") {
        g_cfg.displayStatusBar = on;
        apply_status_visibility();
    } else if (id == "displayMenuBar") {
        g_cfg.displayMenuBar = on;
        apply_menu_visibility(on);
    } else if (id == "enableScrollAnimation") {
        g_cfg.enableScrollAnimation = on;
    } else if (id == "enableHoverPreview") {
        g_cfg.enableHoverPreview = on;
    } else if (id == "text_align_justify") {
        g_cfg.text_align_justify = on;
        eff |= kSetEffectRelayout;
    } else if (id == "enableTabs") {
        tabs_set_mode_impl(on);
    } else if (id == "rememberLastFile") {
        g_cfg.remember_last_file = on;
    } else if (id == "restoreTabs") {
        g_cfg.restore_last_tabs = on;
    } else if (id == "defaultContinuous") {
        g_cfg.default_continuous = on;
    } else if (id == "enableEPUBFonts") {
        g_cfg.enableEPUBFonts = on;
        eff |= kSetEffectRelayout;
    } else if (id == "bodyFontOverride") {
        g_cfg.body_font_override = on;
        eff |= kSetEffectRelayout;
    } else if (id == "bodyFontFamilyOverride") {
        g_cfg.body_font_family_override = on;
        eff |= kSetEffectRelayout;
    } else if (id == "displayScrollBar") {
        g_cfg.displayScrollBar = on;
        if (g_host.vscroll) {
            g_host.vscroll->Show(on);
            if (auto* par = g_host.vscroll->GetParent()) par->Layout();
        }
    } else if (id == "tooltipCtrlHover") {
        g_cfg.tooltipCtrlHover = on;
    } else if (id == "enableCSS") {
        g_cfg.enableCSS = on;
        eff |= kSetEffectRelayout;
    } else if (id == "enableGlobalCSS") {
        g_cfg.enableGlobalCSS = on;
        eff |= kSetEffectRelayout;
    } else if (id.rfind("status_item_", 0) == 0) {
        g_cfg.statusbar_items[id.substr(12)] = on ? 1 : 0;
        apply_status_visibility();
    } else {
        return 0;
    }

    return eff;
}

void apply_settings_pending(bool themeChanged)
{
    if (themeChanged) commit_theme_change();
    else render_current_chapter();
}

// ---- 快捷键手势 ----

static bool apply_key_gesture(const std::string& act, const std::string& text)
{
    const accel::Def* self = nullptr;
    for (std::size_t i = 0; i < accel::count(); ++i)
        if (act == accel::table()[i].key) { self = &accel::table()[i]; break; }
    if (!self) return false;

    std::vector<cmds::KeyGesture> mine;
    if (!text.empty() && !cmds::parse_gestures(text, mine)) return false;

    if (!text.empty()) {
        auto sigOf = [](const cmds::KeyGesture& g) {
            std::string s;
            s += g.ctrl ? 'C' : '-';
            s += g.shift ? 'S' : '-';
            s += g.alt ? 'A' : '-';
            s += ':' + std::to_string(g.key);
            return s;
        };
        std::set<std::string> sigs;
        for (const auto& g : mine) sigs.insert(sigOf(g));
        for (std::size_t i = 0; i < accel::count(); ++i) {
            const auto& d = accel::table()[i];
            if (act == d.key) continue;
            const auto it = g_cfg.keys.find(d.key);
            const std::string raw = (it != g_cfg.keys.end()) ? it->second : std::string(d.def);
            if (raw.empty()) continue;
            std::vector<cmds::KeyGesture> other;
            if (!cmds::parse_gestures(raw, other)) continue;
            for (const auto& g : other) {
                if (sigs.count(sigOf(g))) {
                    set_status_text(std::string(lang::tr("dlg.prefs.keys_conflict")) + " " +
                                    lang::tr(d.labelKey));
                    return false;
                }
            }
        }
    }
    if (text == self->def) g_cfg.keys.erase(act);
    else g_cfg.keys[act] = text;
    g_cfg.save_global();
    return true;
}

// ---- 设置页文本项变更 ----

int on_settings_text_change(const std::string& id, const std::string& text)
{
    char* end = nullptr;
    int eff = 0;
    if (id == "font_size") {
        const long v = std::strtol(text.c_str(), &end, 10);
        if (end == text.c_str() || v < 8 || v > 72) return -1;
        if (static_cast<int>(v) == g_cfg.font_size) return -1;
        g_cfg.font_size = static_cast<int>(v);
        eff |= kSetEffectRelayout;
    } else if (id == "line_height") {
        const float v = std::strtof(text.c_str(), &end);
        if (end == text.c_str() || !(v >= 1.0f && v <= 3.0f)) return -1;
        if (v > g_cfg.line_height - 0.001f && v < g_cfg.line_height + 0.001f) return -1;
        g_cfg.line_height = v;
        eff |= kSetEffectRelayout;
    } else if (id == "document_width") {
        const long v = std::strtol(text.c_str(), &end, 10);
        if (end == text.c_str() || v < 300 || v > 2000) return -1;
        if (static_cast<int>(v) == g_cfg.document_width) return -1;
        g_cfg.document_width = static_cast<int>(v);
        eff |= kSetEffectRelayout;
    } else if (id == "first_line_indent") {
        const float v = std::strtof(text.c_str(), &end);
        if (end == text.c_str() || !(v >= 0.0f && v <= 4.0f)) return -1;
        if (v > g_cfg.first_line_indent_em - 0.001f && v < g_cfg.first_line_indent_em + 0.001f) return -1;
        g_cfg.first_line_indent_em = v;
        eff |= kSetEffectRelayout;
    } else if (id == "cjk_latin_spacing") {
        const float v = std::strtof(text.c_str(), &end);
        if (end == text.c_str() || !(v >= 0.0f && v <= 0.5f)) return -1;
        if (v > g_cfg.cjk_latin_spacing_em - 0.001f && v < g_cfg.cjk_latin_spacing_em + 0.001f) return -1;
        g_cfg.cjk_latin_spacing_em = v;
        // 只影响绘制笔位，不重排（换行结果必须与关闭时一致）。
        eff |= kSetEffectRepaint;
    } else if (id == "paragraph_spacing") {
        const long v = std::strtol(text.c_str(), &end, 10);
        if (end == text.c_str() || v < 0 || v > 40) return -1;
        if (static_cast<int>(v) == g_cfg.paragraph_spacing_px) return -1;
        g_cfg.paragraph_spacing_px = static_cast<int>(v);
        eff |= kSetEffectRelayout;
    } else if (id == "mru_max") {
        const long v = std::strtol(text.c_str(), &end, 10);
        if (end == text.c_str() || v < 1 || v > 30) return -1;
        if (static_cast<int>(v) == g_cfg.mru_max) return -1;
        g_cfg.mru_max = static_cast<int>(v);
        if (g_cfg.mru.size() > static_cast<size_t>(g_cfg.mru_max))
            g_cfg.mru.resize(static_cast<size_t>(g_cfg.mru_max));
    } else if (id == "autoscroll_px") {
        const long v = std::strtol(text.c_str(), &end, 10);
        if (end == text.c_str() || v < 0 || v > 3000) return -1;
        if (static_cast<int>(v) == g_cfg.autoscroll_px) return -1;
        g_cfg.autoscroll_px = static_cast<int>(v);
        autoscroll_sync();
    } else if (id == "bg_dim") {
        const long v = std::strtol(text.c_str(), &end, 10);
        if (end == text.c_str() || v < 0 || v > 100) return -1;
        const float f = static_cast<float>(v) / 100.0f;
        if (f > g_cfg.bg_image_dim - 0.001f && f < g_cfg.bg_image_dim + 0.001f) return -1;
        g_cfg.bg_image_dim = f;
    } else if (id == "tooltip_delay") {
        const long v = std::strtol(text.c_str(), &end, 10);
        if (end == text.c_str() || v < 0 || v > 2000) return -1;
        if (static_cast<int>(v) == g_cfg.tooltip_delay_ms) return -1;
        g_cfg.tooltip_delay_ms = static_cast<int>(v);
    } else if (id == "tooltip_width") {
        const long v = std::strtol(text.c_str(), &end, 10);
        if (end == text.c_str() || v < 200 || v > 900) return -1;
        if (static_cast<int>(v) == g_cfg.tooltip_width) return -1;
        g_cfg.tooltip_width = static_cast<int>(v);
    } else if (id.rfind("key_", 0) == 0) {
        apply_key_gesture(id.substr(4), text);
        return -1;
    } else {
        return -1;
    }
    return eff;
}

// ---- 设置页枚举循环 ----

int settings_reading_avail_width()
{
    // 版心宽以文档 CSS px 计，可用宽 = 视口宽（DIP / zoom）；zoom 恒为 1 的文本书
    // 直接等于画布宽。取整到像素，避免把 599.6 当成放得下 600。
    const float avail = ui_portable::viewport_w_doc();
    return avail > 0.0f ? static_cast<int>(avail) : 0;
}

namespace {

// 界面缩放下拉的取值序列：0 = 跟随系统，其余为替换系统缩放的绝对倍率。
static const int kUiScalePercent[6] = { 0, 100, 125, 150, 175, 200 };

int cycle_option_count(const std::string& id)
{
    if (id == "themeMode") return 3;
    if (id == "defaultLayoutMode") return 4;
    if (id == "widthMode") return 2;
    if (id == "bgMode") return 3;
    if (id == "uiScale") return 6;
    return 0;
}

int cycle_current_index(const std::string& id)
{
    if (id == "themeMode") return std::clamp(g_cfg.theme_mode, 0, 2);
    if (id == "defaultLayoutMode") return std::clamp(g_cfg.default_layout_mode, 0, 3);
    if (id == "widthMode") return g_cfg.width_mode ? 1 : 0;
    if (id == "bgMode") return std::clamp(g_cfg.bg_image_mode, 0, 2);
    if (id == "uiScale") {
        for (int i = 0; i < 6; ++i)
            if (kUiScalePercent[i] == g_cfg.ui_scale) return i;
        return 0;
    }
    return 0;
}

// 直接落到目标下标（下拉菜单选项）与循环共用同一通道（落盘由设置页统一提交）。
int apply_cycle_index(const std::string& id, int index)
{
    int eff = 0;
    if (id == "themeMode") {
        g_cfg.theme_mode = std::clamp(index, 0, 2);
        eff |= kSetEffectTheme;
        if (g_cfg.theme_mode == 2) {
            theme::ThemeTokens custom;
            if (custom_theme::build_from_settings(g_cfg.custom_bg, g_cfg.custom_fg, g_cfg.custom_accent, custom))
                app_theme::apply_custom(custom);
            else
                set_status_text(std::string(lang::tr_or("theme.custom.missing_colors",
                    "自定义主题颜色未设置：保持当前主题")));
        } else if (g_cfg.theme_mode == 1) {
            app_theme::apply_preset(system_appearance::is_dark() ? theme::DARK : theme::LIGHT);
        } else {
            app_theme::apply_preset(std::clamp(g_cfg.theme_id, 0, 4));
        }
    } else if (id == "defaultLayoutMode") {
        g_cfg.default_layout_mode = std::clamp(index, 0, 3);
    } else if (id == "widthMode") {
        g_cfg.width_mode = index ? 1 : 0;
        eff |= kSetEffectRelayout;
    } else if (id == "bgMode") {
        g_cfg.bg_image_mode = std::clamp(index, 0, 2);
    } else if (id == "uiScale") {
        // 界面缩放只改「1 CSS px 折多少设备像素」：立即生效（窗口物理像素不变，
        // DIP 视口按倍率变化 → 布局重算、像素缓存按 dsf 自然失效），不重启。
        g_cfg.ui_scale = kUiScalePercent[std::clamp(index, 0, 5)];
        plat::apply_ui_scale(g_cfg.ui_scale >= 100 ? g_cfg.ui_scale / 100.0 : 0.0);
        eff |= kSetEffectRelayout;
    } else {
        return 0;
    }
    return eff;
}

} // namespace

int on_settings_cycle(const std::string& id)
{
    const int n = cycle_option_count(id);
    if (n <= 0) return 0;
    return apply_cycle_index(id, (cycle_current_index(id) + 1) % n);
}

int on_settings_cycle_set(const std::string& id, int index)
{
    const int n = cycle_option_count(id);
    if (n <= 0) return 0;
    if (std::clamp(index, 0, n - 1) == cycle_current_index(id)) return 0;
    return apply_cycle_index(id, index);
}

// ---- 数据目录 / 背景 / 快捷键重置 ----

std::string settings_effective_data_dir()
{
    return resolve_data_dir();
}

bool on_settings_data_dir(const std::string& dir8)
{
    const std::string prevDir = g_cfg.data_dir;
    const std::string prevEffective = resolve_data_dir();
    bool fellBack = false;
    g_cfg.data_dir = dir8;
    const std::string newEffective = resolve_data_dir(&fellBack);
    if (fellBack) {
        g_cfg.data_dir = prevDir;
        set_status_text(std::string(lang::tr("dlg.prefs.data_dir_invalid")));
        return false;
    }
    copy_record_files(prevEffective, newEffective);
    g_cfg.save_global();
    return true;
}

void on_settings_bg_image(const std::string& path8)
{
    g_cfg.bg_image_path = path8;
    g_cfg.save_global();
}

void on_settings_reset_keys()
{
    g_cfg.keys.clear();
    g_cfg.save_global();
}

void open_data_dir()
{
    const std::string dir = resolve_data_dir();
    if (dir.empty()) return;
    std::string url = "file:///" + dir;
    for (char& ch : url) if (ch == '\\') ch = '/';
    wxLaunchDefaultBrowser(wxString::FromUTF8(url.c_str()));
}

} // namespace ui_portable
