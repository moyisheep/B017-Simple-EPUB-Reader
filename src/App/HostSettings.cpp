// HostSettings.cpp —— 从 HostContract.cpp 拆出的设置/主题/状态栏管理。
// 改设置页逻辑时只重编本文件，不重编 HostContract 的渲染/滚动/开书管线。
#include "HostInternal.h"

#include "../Widgets/Widgets.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <string>
#include <vector>

#include "AppTheme.h"
#include "ThemeManager.h"
#include "Commands.h"
#include "ReadingStateHost.h"
#include "../Core/Lang.h"
#include "../Core/Theme.h"
#include "../Core/CustomTheme.h"
#include "../Core/SystemAppearance.h"
#include "../Render/SdlFont.h"   // sdl_detail::set_image_dim_gain（夜间图片调暗）

namespace ui_portable {

namespace {
// 掩码 → 旧效果位（设置窗聚合用）。定义在文件末尾的状态根段，这里前置声明。
int effect_bits_to_legacy(reading::StateMask changed);
} // namespace

// ---- 布局/刷新 ----

namespace {

// 根树手工布局（替代原 wxBoxSizer 链）：帧 → 根面板 → 标签条 / 分栏宿主 / 状态栏，
// 分栏宿主内再排目录与「画布 + 纵向滚动条」。
void layout_host_tree() {
    if (!g_host.splitter) return;
    widgets::Widget* root = g_host.splitter->parent();
    if (!root) return;
    widgets::Widget* frameW = root->parent();
    const widgets::Size sz = frameW ? frameW->rect().size() : root->rect().size();
    if (sz.x <= 0 || sz.y <= 0) return;
    // 菜单栏是 frame 的兄弟（不是 root 的子窗）：先给它顶部一行，root 再往下让出这块。
    int top = 0;
    if (g_host.uiBar && g_host.uiBar->parent() == frameW && g_host.uiBar->visible()) {
        const int mh = g_host.uiBar->rect().h > 0 ? g_host.uiBar->rect().h : 28;
        g_host.uiBar->set_rect(widgets::Rect(0, 0, sz.x, mh));
        top = mh;
    }
    const int H = std::max(0, sz.y - top);
    root->set_rect(widgets::Rect(0, top, sz.x, H));
    int y = 0;
    if (g_host.tabStrip && g_host.tabStrip->visible()) {
        const int th = g_host.tabStrip->rect().h > 0 ? g_host.tabStrip->rect().h : 34;
        g_host.tabStrip->set_rect(widgets::Rect(0, 0, sz.x, th));
        y = th;
    }
    const int sh = (g_host.statusRow && g_host.statusRow->visible()) ? g_host.statusRow->rect().h : 0;
    g_host.splitter->set_rect(widgets::Rect(0, y, sz.x, std::max(0, H - y - sh)));
    if (g_host.statusRow && sh > 0) g_host.statusRow->set_rect(widgets::Rect(0, H - sh, sz.x, sh));
    if (g_host.canvasWrap) {
        const widgets::Size ws = g_host.canvasWrap->rect().size();
        int sbw = (g_host.vscroll && g_host.vscroll->visible()) ? g_host.vscroll->rect().w : 0;
        if (g_host.vscroll && g_host.vscroll->visible() && sbw <= 0) sbw = 12;   // 首次布局前宽还是 0
        if (g_host.canvas) g_host.canvas->set_rect(widgets::Rect(0, 0, std::max(0, ws.x - sbw), ws.y));
        if (g_host.vscroll) g_host.vscroll->set_rect(widgets::Rect(ws.x - sbw, 0, sbw, ws.y));
    }
    g_host.splitter->Layout();
}

}  // namespace

void layout_host() {
    // 重入保护：set_rect 会同步回调 on_size_changed（画布 resize → update_viewport_geometry
    // → sync_nav → update_status_context → apply_status_visibility → layout_host），
    // 不设闸这里会无限递归（实测启动即栈溢出 0xC00000FD）。
    static bool inLayout = false;
    if (inLayout) return;
    struct Guard { bool& f; ~Guard() { f = false; } } guard{inLayout};
    inLayout = true;
    const widgets::Size canvasBefore = g_host.canvas ? g_host.canvas->client_size() : widgets::Size(0, 0);
    const float scrollBefore = g_host.active ? g_host.active->scroll_y : 0.0f;
    layout_host_tree();
    apply_toc_visibility();          // 目录三态：收起 / <680 DIP 整宽覆盖 / ≥680 并排
    toc_sync_overlay_geometry();     // 覆盖态：目录铺满内容区（非覆盖态无操作）
    if (g_host.splitter) g_host.splitter->Layout();
    // 画布几何没变就不重排：窄窗覆盖层显示/收起正是这种（目录不吃宽度），
    // 而 render_current_chapter 末尾的 apply_pending_anchor() 会把 scroll_y 重新
    // 锚到上一次记录的锚点——实测收起目录把 1200 拉回 808。只补一帧并还原位置。
    const widgets::Size canvasAfter = g_host.canvas ? g_host.canvas->client_size() : widgets::Size(0, 0);
    if (canvasBefore == canvasAfter) {
        if (g_host.active) g_host.active->scroll_y = scrollBefore;
        update_viewport_geometry();
        return;
    }
    render_current_chapter();
}

void refresh_view() {
    if (g_host.canvas) g_host.canvas->invalidate();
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
    // 全屏期间状态栏一律不显示（同 apply_menu_visibility）。g_cfg 不动，退出即复原。
    // 两行口径（2026-12-22）：行一是瞬时信息（打开失败/复制成功…），**即使所有可选字段
    // 都关掉，它也要有地方显示**，所以不再用「有没有可见字段」决定整条显隐；
    // 字段全关时行二整行收起、高度回落到单行（见 StatusBarView::ApplyHeight）。
    const bool show = !g_fullscreen_mode && g_cfg.displayStatusBar;
    g_host.statusRow->show(show);
    layout_host();
}

// ---- 主题 ----

void apply_panel_theme() {
    const theme::ThemeTokens& tk = theme::current();
    if (g_host.toc) g_host.toc->ApplyTheme();
    if (g_host.canvasWrap) g_host.canvasWrap->invalidate();
}

// 夜间图片亮度增益（0..255）：跟随主题——亮色主题下任何档位都原样，暗色主题按用户档位压暗。
// 只作用于图片合成（含页位图/插图/背景图），文字字形与矢量装饰走别的通道，不受影响。
int image_dim_gain() {
    if (!theme::is_dark()) return 255;
    switch (std::clamp(g_cfg.image_dim, 0, 2)) {
        case 0: return 255;    // 原样
        case 2: return 191;    // 更暗 ≈ 0.75
        default: return 217;   // 调暗 ≈ 0.85
    }
}

void apply_image_dim() { render::sdl_detail::set_image_dim_gain(image_dim_gain()); }

void apply_theme_and_relayout() {
    obs::crumb("theme", "id=" + std::to_string(g_cfg.theme_id));
    theme_mgr::notify();
    apply_image_dim();   // 主题切换后图片亮度跟着变（暗色压暗 / 亮色复原）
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

// 真正的字段写回逻辑（不含状态根发布）。外部只能走下面的包装函数，
// 这样「改设置 → 算掩码 → 跑失效」不可能被某个新分支漏掉。
static int on_settings_control_change_impl(const std::string& id, bool on)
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
    } else if (id == "bookCustomStyle") {
        // 书内覆盖开关不是一个字段，走专门入口（写/删 [books.<hash>] 并被发布）。
        reading_set_book_custom(on);
        eff |= kSetEffectRelayout;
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
            g_host.vscroll->show(on);
            layout_host();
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

// 设置项开关的统一出口：改写字段 → 落账（全局或本书覆盖）→ 发布掩码并失效。
// 返回值里的效果位由**掩码**决定，处理函数忘了 eff |= ... 也不会让设置不生效。
int on_settings_control_change(const std::string& id, bool on)
{
    const int eff = on_settings_control_change_impl(id, on);
    reading_capture_edits();
    const reading::StateMask changed = reading_state_publish();
    return eff | effect_bits_to_legacy(changed);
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
                    set_status_error(std::string(lang::tr("dlg.prefs.keys_conflict")) + " " +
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

static int on_settings_text_change_impl(const std::string& id, const std::string& text)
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

// 设置页文本项的统一出口（与开关同一套落账/发布语义）。
int on_settings_text_change(const std::string& id, const std::string& text)
{
    const int eff = on_settings_text_change_impl(id, text);
    if (eff < 0) return eff;   // 未变/无效：不动状态根
    reading_capture_edits();
    const reading::StateMask changed = reading_state_publish();
    return eff | effect_bits_to_legacy(changed);
}

// ---- 设置页枚举循环 ----

int settings_reading_avail_width()
{
    // 版心宽以文档 CSS px 计，可用宽 = 视口宽（DIP / zoom）；zoom 恒为 1 的文本书
    // 直接等于画布宽。取整到像素，避免把 599.6 当成放得下 600。
    const float avail = ui_portable::viewport_w_doc();
    return avail > 0.0f ? static_cast<int>(avail) : 0;
}

// 界面缩放下拉的取值序列：0 = 跟随系统，其余为替换系统缩放的绝对倍率。
static const int kWindowScalePercent[6] = { 0, 100, 125, 150, 175, 200 };

namespace {
// 中文字族档位的字面名。雅黑是默认：宋体系在 16px/1.25 下笔画只有 1px 宽，
// 墨覆盖率 ~8.3% vs 雅黑 ~14.9%，正文会显灰发虚（12-23 实测指纹）。
constexpr const char* kCjkFontYahui = "Microsoft YaHei";
constexpr const char* kCjkFontSong = "Source Han Serif SC";
} // namespace

int cjk_font_index(const std::string& family)
{
    if (family == kCjkFontYahui) return 0;
    if (family == kCjkFontSong) return 1;
    return 2;   // 空串或未知族名 = 跟随系统
}

std::string cjk_font_name_of(int index)
{
    if (index == 0) return kCjkFontYahui;
    if (index == 1) return kCjkFontSong;
    return std::string();
}

int cycle_option_count(const std::string& id)
{
    if (id == "themeMode") return 3;
    if (id == "defaultLayoutMode") return 4;
    if (id == "widthMode") return 2;
    if (id == "bgMode") return 3;
    if (id == "uiScale") return 6;
    if (id == "imageDim") return 3;
    if (id == "cjkFont") return 3;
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
            if (kWindowScalePercent[i] == g_cfg.ui_scale) return i;
        return 0;
    }
    if (id == "imageDim") return std::clamp(g_cfg.image_dim, 0, 2);
    if (id == "cjkFont") return cjk_font_index(g_cfg.cjk_font_name);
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
                set_status_error(std::string(lang::tr_or("theme.custom.missing_colors",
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
    } else if (id == "cjkFont") {
        g_cfg.cjk_font_name = cjk_font_name_of(std::clamp(index, 0, 2));
        eff |= kSetEffectRelayout;
    } else if (id == "bgMode") {
        g_cfg.bg_image_mode = std::clamp(index, 0, 2);
    } else if (id == "uiScale") {
        // 界面缩放只改「1 CSS px 折多少设备像素」：立即生效（窗口物理像素不变，
        // DIP 视口按倍率变化 → 布局重算、像素缓存按 dsf 自然失效），不重启。
        g_cfg.ui_scale = kWindowScalePercent[std::clamp(index, 0, 5)];
        plat::apply_ui_scale(g_cfg.ui_scale >= 100 ? g_cfg.ui_scale / 100.0 : 0.0);
        eff |= kSetEffectRelayout;
    } else if (id == "imageDim") {
        // 图片亮度档位：只改合成增益，不动版式；已烘焙的位图缓存要作废才会看到新亮度。
        const int prev = image_dim_gain();
        g_cfg.image_dim = std::clamp(index, 0, 2);
        apply_image_dim();
        if (image_dim_gain() != prev) {
            unit_raster_invalidate();
            g_host.bands[0].valid = false;
            g_host.bands[1].valid = false;
            invalidate_base_frame();
            eff |= kSetEffectRelayout;
        }
    } else {
        return 0;
    }
    return eff;
}

int on_settings_cycle(const std::string& id)
{
    const int n = cycle_option_count(id);
    if (n <= 0) return 0;
    const int eff = apply_cycle_index(id, (cycle_current_index(id) + 1) % n);
    if (!eff) return eff;
    reading_capture_edits();
    return eff | effect_bits_to_legacy(reading_state_publish());
}

int on_settings_cycle_set(const std::string& id, int index)
{
    const int n = cycle_option_count(id);
    if (n <= 0) return 0;
    if (std::clamp(index, 0, n - 1) == cycle_current_index(id)) return 0;
    const int eff = apply_cycle_index(id, index);
    if (!eff) return eff;
    reading_capture_edits();
    return eff | effect_bits_to_legacy(reading_state_publish());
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
        set_status_error(std::string(lang::tr("dlg.prefs.data_dir_invalid")));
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
    SDL_OpenURL(url.c_str());
}

// ---- SIMP-123 界面（UI）字体族 ----

void apply_ui_font()
{
    plat::set_ui_font_setting(g_cfg.ui_font_family);
    // 界面文字按新字体重绘：菜单栏走壳层同步钩子；目录栏/状态栏/画布与订阅了主题的
    // 窗口（设置页、统计页、看图）各自 invalidate。正文字体与排版不受影响（不重排）。
    if (g_host.themeChanged) g_host.themeChanged();
    theme_mgr::notify();
    apply_status_theme();
    apply_panel_theme();
    refresh_view();
}

void on_settings_ui_font_reset()
{
    if (g_cfg.ui_font_family.empty()) return;
    g_cfg.ui_font_family.clear();
    apply_ui_font();
    g_cfg.save_global();
}

std::string settings_ui_font_label()
{
    if (!g_cfg.ui_font_family.empty()) return g_cfg.ui_font_family;
    const std::string def = plat::ui_font_default();
    if (def.empty()) return std::string(lang::tr_or("dlg.prefs.ui_font_system", "系统默认"));
    return def + std::string(lang::tr_or("dlg.prefs.ui_font_auto_suffix", "（默认）"));
}

// ============================================================
// SIMP-29 阅读状态根：发布 / 失效 / 书内覆盖层
// ============================================================

namespace {
// 进程内唯一状态根。UI 线程独占写；热路径只读 snapshot()。
reading::ReadingState g_readState;

int effect_bits_to_legacy(reading::StateMask changed)
{
    int eff = 0;
    if (reading::has_effect(changed, reading::kEffectRelayout)) eff |= kSetEffectRelayout;
    if (reading::has_effect(changed, reading::kEffectTheme)) eff |= kSetEffectTheme;
    if (reading::has_effect(changed, reading::kEffectRepaint)) eff |= kSetEffectRepaint;
    return eff;
}
} // namespace

const reading::Snapshot& reading_state() { return g_readState.snapshot(); }

reading::ReadingValues reading_current_values() { return g_cfg.reading_values(); }

void reading_state_invalidate(reading::StateMask changed)
{
    if (!changed) return;
    // SIMP-97：重排类变化（字号/行距/版宽…）改前先抓视口首字符，落地后回滚。
    if (reading::has_effect(changed, reading::kEffectRelayout)) capture_reflow_anchor();

    // ① 度量缓存（宽度缓存 + 章高度表）
    if (reading::has_effect(changed, reading::kEffectMeasure)) {
        // 宽度缓存的键只含（字面, 字号, 字距）。行距/版心/挤压开关都不在键里，
        // 不清就会拿上一口径的 advance 断行：症状是「改了字号/开了挤压，行末还是
        // 老位置」，而下一章又对了（新键）——最难查的一类。
        render::invalidate_text_metrics();
        // 章高度表：清就绪位与键，下一次 ensure_book_metrics 按新 layout_key 重建。
        // 不清的后果是滚动条长度与「跳到最后」落点仍按旧章高算（滚到头不是文末）。
        g_host.active->bookMetricsReady = false;
        g_host.active->bookMetricsFontSize = -1;
        g_host.active->bookMetricsLineHeight = -1.0f;
        g_host.active->bookMetricsLayoutW = -1;
        g_host.active->bookMetricsFontFamily.clear();
        g_host.active->bookMetricsLoadedFile.clear();
        // worker 预排版的文档是用旧样式建的：留着会被采纳，症状是「先闪一帧旧排版
        // 再跳成新的」。
        prelayout_clear_unadopted();
    }

    // ② 视图口径（缩放/双页/竖排/连续）
    if (reading::has_effect(changed, reading::kEffectView)) {
        // 基帧与瓦片是上一模式的几何，不清会看到上一模式的残留条带。
        invalidate_base_frame();
        unit_raster_invalidate();
        g_host.bands[0].valid = false;
        g_host.bands[1].valid = false;
    }

    // ③ 只改绘制笔位（中西文间隙）：文档不用重建，但离屏基帧里已画了旧笔位，
    //    不失效就「设置生效了、屏幕还是旧的，直到滚一下才变」。
    if (reading::has_effect(changed, reading::kEffectRepaint) &&
        !reading::has_effect(changed, reading::kEffectRelayout)) {
        invalidate_base_frame();
        refresh_view();
    }

    // ④ 主题：token 已由 app_theme 层写好，这里只重取并重画（含背景图重缩放）。
    //    不重画的症状是「换主题后正文还是旧配色，切一章才好」。
    if (reading::has_effect(changed, reading::kEffectTheme)) {
        apply_panel_theme();
        apply_status_theme();
        invalidate_base_frame();
        unit_raster_invalidate();
        refresh_view();
    }

    // ⑤ 重排：文档缓存按 layout_key 比较，键变了自然重建；这里只负责触发一次。
    //    不触发的症状就是最初那个 bug 本身：「设置项存在但不生效」。
    if (reading::has_effect(changed, reading::kEffectRelayout)) render_current_chapter();
}

reading::StateMask reading_state_publish()
{
    const reading::ReadingValues now = g_cfg.reading_values();
    if (g_readState.generation() == 0) {
        // 首帧：只建立基线。此时缓存全空，跑失效没有意义（也无从失效）。
        g_readState.reset(now);
        return 0;
    }
    const reading::StateMask changed = g_readState.publish(now);
    if (changed) reading_state_invalidate(changed);
    return changed;
}

void reading_capture_edits()
{
    // 没有书内覆盖 → 字段就是全局默认，直接同步权威副本。
    if (!g_cfg.book_layer_active) {
        g_cfg.global_values = g_cfg.reading_values();
        return;
    }
    const std::string key = reading_book_key();
    if (key.empty()) {
        // 覆盖还开着但书没了（切到主页/关书）：退回全局，避免把全局写坏。
        g_cfg.book_layer_active = false;
        g_cfg.global_values = g_cfg.reading_values();
        return;
    }
    reading::BookOverride ov;
    if (const auto* prev = g_cfg.book_override(key)) ov = *prev;
    ov.use_custom = true;
    ov.book_path = (g_host.active && g_host.active->book)
                       ? g_host.active->book->get_book_path()
                       : std::string();
    ov.values = g_cfg.reading_values();
    g_cfg.set_book_override(key, std::move(ov));
}

void reading_state_commit_and_redraw()
{
    reading_capture_edits();
    // 发布命中重排时 invalidation 已经触发一次 render_current_chapter；
    // 值没变（到边界了/重复按）时补一帧，保持「按了就有反应」。
    if (reading_state_publish() == 0) render_current_chapter();
}

std::string reading_book_key()
{
    if (!g_host.active || !g_host.active->book) return std::string();
    const std::string path = g_host.active->book->get_book_path();
    if (path.empty()) return std::string();
    std::uint64_t size = 0, mtime = 0;
    file_stamp(path, size, mtime);
    return reading::book_key_hex(reading::book_key(path, size, mtime));
}

bool reading_apply_book_layer()
{
    if (!g_host.active) return false;
    const std::string key = reading_book_key();
    const reading::BookOverride* ov = key.empty() ? nullptr : g_cfg.book_override(key);
    reading::ReadingValues effective = reading::resolve(g_cfg.global_values, ov);
    // 视图三态（布局模式/竖排/连续）的权威在每标签 ReadingViewPrefs（刚由
    // reading_prefs_reload 写好并镜像进 g_cfg）。覆盖层不接管这三项：否则书里存的
    // 旧快照会把用户刚切的「双页/竖排」顶回旧值，表现为「切了模式，下次开书又变回去」。
    const reading::ReadingValues mirror = g_cfg.reading_values();
    effective.layout_mode = mirror.layout_mode;
    effective.vertical = mirror.vertical;
    effective.continuous = mirror.continuous;
    g_cfg.write_values(effective);
    g_cfg.book_layer_active = (ov != nullptr && ov->use_custom);
    reading_state_publish();
    return g_cfg.book_layer_active;
}

bool reading_book_custom() { return g_cfg.book_layer_active; }

void reading_set_book_custom(bool on)
{
    const std::string key = reading_book_key();
    if (key.empty()) {
        // 无书：开关不适用。留痕（不静默），面板据此保持灰态。
        std::fprintf(stderr, "[reading] book custom toggle ignored: no open book\n");
        return;
    }
    if (on) {
        reading::BookOverride ov;
        ov.use_custom = true;
        ov.book_path = g_host.active->book ? g_host.active->book->get_book_path() : std::string();
        ov.values = g_cfg.reading_values();   // 以「当前生效值」为起点，切过去视觉不跳
        g_cfg.set_book_override(key, std::move(ov));
        g_cfg.book_layer_active = true;
    } else {
        // 关掉 = 删除这一本书的覆盖项（不保留半份值：再次打开时不知道写回哪个版本）。
        g_cfg.clear_book_override(key);
        g_cfg.book_layer_active = false;
        g_cfg.write_values(g_cfg.global_values);
    }
    g_cfg.save_global();
    reading_state_publish();
    render_current_chapter();
}

} // namespace ui_portable
