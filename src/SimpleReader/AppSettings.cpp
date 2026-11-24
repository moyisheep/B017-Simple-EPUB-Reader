#include "AppSettings.h"

// 全局设置持久化：TOML（toml++ v3.4.0 单头，third_party/tomlpp/toml.hpp）。
// 结构沿用原 INI 的 section/键名（view/comic/typography/window/theme/statusbar），
// 保证 INI→TOML 迁移逐键可核对、用户设置零丢失。
//
// 迁移：启动时若 settings.toml 不存在而 settings.ini 存在（旧 Windows INI），
// 经 plat::read_legacy_ini 读取全键 → 写 settings.toml → 旧 ini 改名 settings.ini.bak
// （备份语义，绝不删除）。无旧 INI 场景（Linux / 新装）直接 TOML-only。
// B7：平台守卫 / 宽路径 / INI profile API 全部收敛到 plat 适配层。

#include "../platform/Platform.h"
#include <toml.hpp>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cctype>
#include <sstream>
#include <vector>
#include <exception>
#include <filesystem>
#include <system_error>

namespace fs = std::filesystem;

namespace {

    // 配置目录 UTF-8（plat 后端：SR_SETTINGS_DIR > APPDATA/XDG/HOME）
    std::string settings_dir8()
    {
        return plat::config_dir();
    }

    bool read_file(const std::string& path8, std::string& out)
    {
        FILE* f = plat::fopen_utf8(path8, "rb");
        if (!f) return false;
        char buf[4096];
        size_t n = 0;
        while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
        std::fclose(f);
        return true;
    }

    bool write_file(const std::string& path8, const std::string& data)
    {
        FILE* f = plat::fopen_utf8(path8, "wb");
        if (!f) return false;
        const bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
        std::fclose(f);
        return ok;
    }

    // [statusbar] 键集：与 Constants.h kStatusItems 的 ini_key 一致（ASCII）
    const char* const kStatusKeys[] = {
        "info", "progress", "current", "time", "font_name", "font_size",
        "line_height", "doc_width", "zoom", "format", "frame_rate", "hover_text" };

    // 原 INI 的 background = "r,g,b" 字符串；夜间模式下沿用深色（与原逻辑一致）
    void apply_background(AppSettings& s, const std::string& bg)
    {
        int r = 0, g = 0, b = 0;
        char c1 = 0, c2 = 0;
        std::istringstream iss(bg);
        if ((iss >> r >> c1 >> g >> c2 >> b) && c1 == ',' && c2 == ',' && s.night_mode == 0)
            s.background_color = Color4F{ r / 255.0f, g / 255.0f, b / 255.0f, 1.0f };
    }

    // 旧 INI 快照 → AppSettings（键集/默认值与原 ini 引擎完全一致）
    void apply_legacy(AppSettings& s, const plat::LegacyIni& i)
    {
        s.night_mode    = i.night_mode;
        s.page_mode     = i.page_mode;
        s.ui_lang        = i.ui_lang;
        s.page_preset    = i.page_preset;
        if (s.night_mode) {
            s.background_color = Color4F{ 0.118f, 0.118f, 0.118f, 1.0f };
        }

        s.comic_rtl      = i.comic_rtl;
        s.comic_fit_width = i.comic_fit_width;

        s.enableCSS                 = i.enableCSS;
        s.enableJS                  = i.enableJS;
        s.enableEPUBFonts           = i.enableEPUBFonts;
        s.enableGlobalCSS           = i.enableGlobalCSS;
        s.enableScrollAnimation     = i.enableScrollAnimation;
        s.enableHoverPreview        = i.enableHoverPreview;
        s.enableClickPreview        = i.enableClickPreview;
        s.enableCustomFont          = i.enableCustomFont;
        s.enableFontRealtimePreview = i.enableFontRealtimePreview;
        s.displayTOC                = i.displayTOC;
        s.displayStatusBar          = i.displayStatusBar;
        s.displayMenuBar            = i.displayMenuBar;
        s.displayScrollBar          = i.displayScrollBar;
        s.displayToolbar            = i.displayToolbar;
        s.displayFrameRate          = i.displayFrameRate;
        s.autoscroll_px             = i.autoscroll_px;

        s.font_size      = i.font_size;
        s.line_height    = i.line_height;
        s.document_width = i.document_width;
        s.page_w_mm      = i.page_w_mm;
        s.page_h_mm      = i.page_h_mm;
        s.page_margin_mm = i.page_margin_mm;
        s.tooltip_width  = i.tooltip_width;
        s.font_name      = i.font_name;
        apply_background(s, i.background);

        s.win_x = i.win_x; s.win_y = i.win_y;
        s.win_w = i.win_w; s.win_h = i.win_h;
        s.win_maximized = i.win_maximized;

        s.paragraph_spacing_px       = i.paragraph_spacing_px;
        s.first_line_indent_em       = i.first_line_indent_em;
        s.text_align_justify         = i.text_align_justify;
        s.body_font_override         = i.body_font_override;
        s.body_font_family_override   = i.body_font_family_override;

        s.theme_id = i.theme_id;
        if (s.theme_id < 0) s.theme_id = (s.night_mode ? 2 : 0);

        s.statusbar_items.clear();
        for (const auto& [k, v] : i.statusbar) s.statusbar_items[k] = v;
    }

    // ---- TOML 引擎：全量建表 / 类型化读取 ----
    // toml++ v3.4.0 的 node_view 不支持直接 = 赋值；用 table::insert_or_assign 显式建键。

    toml::table build_doc(const AppSettings& s)
    {
        toml::table doc;

        toml::table view;
        view.insert_or_assign("night_mode", s.night_mode ? 1 : 0);
        view.insert_or_assign("page_mode", s.page_mode);
        view.insert_or_assign("ui_lang", s.ui_lang);
        view.insert_or_assign("page_preset", s.page_preset);
        view.insert_or_assign("enable_css", s.enableCSS ? 1 : 0);
        view.insert_or_assign("enable_js", s.enableJS ? 1 : 0);
        view.insert_or_assign("enable_epub_fonts", s.enableEPUBFonts ? 1 : 0);
        view.insert_or_assign("enable_global_css", s.enableGlobalCSS ? 1 : 0);
        view.insert_or_assign("enable_scroll_animation", s.enableScrollAnimation ? 1 : 0);
        view.insert_or_assign("enable_hover_preview", s.enableHoverPreview ? 1 : 0);
        view.insert_or_assign("enable_click_preview", s.enableClickPreview ? 1 : 0);
        view.insert_or_assign("enable_custom_font", s.enableCustomFont ? 1 : 0);
        view.insert_or_assign("enable_font_realtime_preview", s.enableFontRealtimePreview ? 1 : 0);
        view.insert_or_assign("display_toc", s.displayTOC ? 1 : 0);
        view.insert_or_assign("display_statusbar", s.displayStatusBar ? 1 : 0);
        view.insert_or_assign("display_menubar", s.displayMenuBar ? 1 : 0);
        view.insert_or_assign("display_scrollbar", s.displayScrollBar ? 1 : 0);
        view.insert_or_assign("display_toolbar", s.displayToolbar ? 1 : 0);
        view.insert_or_assign("display_frame_rate", s.displayFrameRate ? 1 : 0);
        view.insert_or_assign("autoscroll_px", s.autoscroll_px);
        doc.insert_or_assign("view", std::move(view));

        toml::table comic;
        comic.insert_or_assign("rtl", s.comic_rtl ? 1 : 0);
        comic.insert_or_assign("fit_width", s.comic_fit_width ? 1 : 0);
        doc.insert_or_assign("comic", std::move(comic));

        toml::table typ;
        typ.insert_or_assign("font_size", s.font_size);
        typ.insert_or_assign("line_height_x100", static_cast<int>(s.line_height * 100.0f + 0.5f));
        typ.insert_or_assign("document_width", s.document_width);
        typ.insert_or_assign("page_w_mm", s.page_w_mm);
        typ.insert_or_assign("page_h_mm", s.page_h_mm);
        typ.insert_or_assign("page_margin_mm", s.page_margin_mm);
        typ.insert_or_assign("tooltip_width", s.tooltip_width);
        typ.insert_or_assign("font_name", s.font_name);
        {
            std::ostringstream bg;
            bg << static_cast<int>(s.background_color.r * 255.0f + 0.5f) << ','
               << static_cast<int>(s.background_color.g * 255.0f + 0.5f) << ','
               << static_cast<int>(s.background_color.b * 255.0f + 0.5f);
            typ.insert_or_assign("background", bg.str());
        }
        typ.insert_or_assign("para_spacing_px", s.paragraph_spacing_px);
        typ.insert_or_assign("indent_em_x100", static_cast<int>(s.first_line_indent_em * 100.0f + 0.5f));
        typ.insert_or_assign("justify", s.text_align_justify ? 1 : 0);
        typ.insert_or_assign("body_font_override", s.body_font_override ? 1 : 0);
        typ.insert_or_assign("body_font_family_override", s.body_font_family_override ? 1 : 0);
        doc.insert_or_assign("typography", std::move(typ));

        toml::table window;
        window.insert_or_assign("x", s.win_x);
        window.insert_or_assign("y", s.win_y);
        window.insert_or_assign("w", s.win_w);
        window.insert_or_assign("h", s.win_h);
        window.insert_or_assign("maximized", s.win_maximized ? 1 : 0);
        doc.insert_or_assign("window", std::move(window));

        toml::table theme;
        theme.insert_or_assign("theme_id", s.theme_id);
        doc.insert_or_assign("theme", std::move(theme));

        toml::table statusbar;
        for (const char* k : kStatusKeys) {
            const auto it = s.statusbar_items.find(k);
            statusbar.insert_or_assign(k, (it == s.statusbar_items.end() || it->second != 0) ? 1 : 0);
        }
        doc.insert_or_assign("statusbar", std::move(statusbar));

        // S-1 阶段 1：[tabs] = 数组 of table，逐条保存快照会话（book_path 即 UTF-8）
        toml::array tabArray;
        for (const auto& ts : s.tabs)
        {
            toml::table tab;
            tab.insert_or_assign("path", ts.book_path);
            tab.insert_or_assign("spine", ts.spine_id);
            tab.insert_or_assign("offset_ratio", static_cast<double>(ts.offset_ratio));
            tab.insert_or_assign("last_active_us", ts.last_active_us);
            tabArray.emplace_back(std::move(tab));
        }
        doc.insert_or_assign("tabs", std::move(tabArray));

        // E4：[keys] 快捷键自定义（用户改动必须回写，否则 save_global 抹掉）
        toml::table keysTable;
        for (const auto& [k, v] : s.keys)
            keysTable.insert_or_assign(k, v);
        doc.insert_or_assign("keys", std::move(keysTable));

        // B3：[session] 会话恢复开关（退出快照仍写入 [tabs]，此处仅控制启动是否恢复）
        toml::table session;
        session.insert_or_assign("restore_last_tabs", s.restore_last_tabs ? 1 : 0);
        doc.insert_or_assign("session", std::move(session));

        return doc;
    }

    void apply_doc(AppSettings& s, const toml::table& doc)
    {
        const auto view = doc["view"];
        s.night_mode = view["night_mode"].value_or<int>(0);
        s.page_mode = view["page_mode"].value_or<int>(0);
        s.ui_lang = view["ui_lang"].value_or<int>(0);
        s.page_preset = view["page_preset"].value_or<int>(0);
        s.enableCSS                 = view["enable_css"].value_or<int>(1) != 0;
        s.enableJS                  = view["enable_js"].value_or<int>(0) != 0;
        s.enableEPUBFonts           = view["enable_epub_fonts"].value_or<int>(1) != 0;
        s.enableGlobalCSS           = view["enable_global_css"].value_or<int>(1) != 0;
        s.enableScrollAnimation     = view["enable_scroll_animation"].value_or<int>(0) != 0;
        s.enableHoverPreview        = view["enable_hover_preview"].value_or<int>(1) != 0;
        s.enableClickPreview        = view["enable_click_preview"].value_or<int>(1) != 0;
        s.enableCustomFont          = view["enable_custom_font"].value_or<int>(0) != 0;
        s.enableFontRealtimePreview = view["enable_font_realtime_preview"].value_or<int>(1) != 0;
        s.displayTOC                = view["display_toc"].value_or<int>(1) != 0;
        s.displayStatusBar          = view["display_statusbar"].value_or<int>(1) != 0;
        s.displayMenuBar            = view["display_menubar"].value_or<int>(1) != 0;
        s.displayScrollBar          = view["display_scrollbar"].value_or<int>(1) != 0;
        s.displayToolbar            = view["display_toolbar"].value_or<int>(1) != 0;
        s.displayFrameRate          = view["display_frame_rate"].value_or<int>(1) != 0;
        s.autoscroll_px             = view["autoscroll_px"].value_or<int>(0);
        if (s.night_mode) {
            s.background_color = Color4F{ 0.118f, 0.118f, 0.118f, 1.0f };
        }

        const auto comic = doc["comic"];
        s.comic_rtl = comic["rtl"].value_or<int>(0) != 0;
        s.comic_fit_width = comic["fit_width"].value_or<int>(1) != 0;

        const auto typ = doc["typography"];
        s.font_size      = typ["font_size"].value_or<int>(16);
        s.line_height    = typ["line_height_x100"].value_or<int>(150) / 100.0f;
        s.document_width = typ["document_width"].value_or<int>(600);
        s.page_w_mm      = typ["page_w_mm"].value_or<int>(210);
        s.page_h_mm      = typ["page_h_mm"].value_or<int>(297);
        s.page_margin_mm = typ["page_margin_mm"].value_or<int>(20);
        s.tooltip_width  = typ["tooltip_width"].value_or<int>(500);
        s.font_name      = typ["font_name"].value_or<std::string>("Georgia");
        apply_background(s, typ["background"].value_or<std::string>(""));
        s.paragraph_spacing_px  = typ["para_spacing_px"].value_or<int>(0);
        s.first_line_indent_em  = typ["indent_em_x100"].value_or<int>(0) / 100.0f;
        s.text_align_justify    = typ["justify"].value_or<int>(0) != 0;
        s.body_font_override        = typ["body_font_override"].value_or<int>(0) != 0;
        s.body_font_family_override = typ["body_font_family_override"].value_or<int>(0) != 0;

        const auto window = doc["window"];
        s.win_x = window["x"].value_or<int>(-1);
        s.win_y = window["y"].value_or<int>(-1);
        s.win_w = window["w"].value_or<int>(-1);
        s.win_h = window["h"].value_or<int>(-1);
        s.win_maximized = window["maximized"].value_or<int>(0) != 0;

        const auto theme = doc["theme"];
        s.theme_id = theme["theme_id"].value_or<int>(-1);
        if (s.theme_id < 0) s.theme_id = (s.night_mode ? 2 : 0);

        const auto statusbar = doc["statusbar"];
        s.statusbar_items.clear();
        for (const char* k : kStatusKeys)
            s.statusbar_items[k] = statusbar[k].value_or<int>(1) ? 1 : 0;

        // S-1 阶段 1：[tabs] 数组 of table → TabSession 集合
        s.tabs.clear();
        if (const auto* tabs = doc["tabs"].as_array())
        {
            for (const auto& entry : *tabs)
            {
                if (const auto* t = entry.as_table())
                {
                    TabSession ts;
                    ts.book_path = (*t)["path"].value_or(std::string(""));
                    ts.spine_id = (*t)["spine"].value_or<int>(0);
                    ts.offset_ratio = static_cast<float>((*t)["offset_ratio"].value_or<double>(0.0));
                    ts.last_active_us = (*t)["last_active_us"].value_or<int64_t>(0);
                    if (!ts.book_path.empty()) s.tabs.push_back(std::move(ts));
                }
            }
        }

        // E4：[keys] 快捷键自定义（动作名 → 手势串；空串=禁用该项）
        s.keys.clear();
        if (const auto* kv = doc["keys"].as_table())
        {
            for (const auto& [k, v] : *kv)
            {
                auto sv = v.value<std::string>();
                if (sv) s.keys[std::string(k.str())] = *sv;
            }
        }

        // B3：[session] 会话恢复开关（缺省 0 = 不恢复上次标签）
        const auto session = doc["session"];
        s.restore_last_tabs = session["restore_last_tabs"].value_or<int>(0) != 0;
    }

} // anonymous namespace

void AppSettings::load_global()
{
    const std::string dir8 = settings_dir8();
    std::error_code ec;
    fs::create_directories(plat::fs_path_from_utf8(dir8), ec);
    const std::string toml_file8 = dir8 + "settings.toml";

    toml::table doc;
    bool have_doc = false;
    bool ini_values_kept = false;   // 迁移已读到 ini 但写 toml 失败：保留已读值，不套默认值

    // 1) 首选 TOML
    std::string text;
    if (fs::exists(plat::fs_path_from_utf8(toml_file8)) && read_file(toml_file8, text)) {
        try {
            doc = toml::parse(text);
            have_doc = true;
        }
        catch (const std::exception&) {
            // 配置损坏：保留字段默认值，不覆盖文件（便于人工修复）
        }
    }

    // 2) 迁移：无 TOML 但有旧 INI → plat 后端读全键 → 写 TOML → ini 改名 .bak
    if (!have_doc) {
        const std::string ini_file8 = dir8 + "settings.ini";
        if (fs::exists(plat::fs_path_from_utf8(ini_file8))) {
            plat::LegacyIni ini;
            if (plat::read_legacy_ini(ini_file8, ini) && ini.present) {
                apply_legacy(*this, ini);
                ini_values_kept = true;
                doc = build_doc(*this);
                std::ostringstream oss;
                oss << toml::default_formatter(doc);
                if (write_file(toml_file8, oss.str())) {
                    have_doc = true;
                    const std::string bak8 = dir8 + "settings.ini.bak";
                    std::error_code renEc;
                    fs::remove(plat::fs_path_from_utf8(bak8), renEc);
                    fs::rename(plat::fs_path_from_utf8(ini_file8),
                               plat::fs_path_from_utf8(bak8), renEc);
                }
            }
        }
    }

    // 3) 应用（迁移路径的 doc 即由迁移后的字段重新生成，读回值一致）。
    //    无文件时套空表 → 全默认值（含 statusbar 全 1）；仅当 ini 已读但写盘失败时
    //    保留已读到的旧值，避免这次启动丢失用户设置。
    if (have_doc || !ini_values_kept) apply_doc(*this, doc);
}

void AppSettings::save_global()
{
    const std::string dir8 = settings_dir8();
    std::error_code ec;
    fs::create_directories(plat::fs_path_from_utf8(dir8), ec);

    const toml::table doc = build_doc(*this);
    std::ostringstream oss;
    oss << toml::default_formatter(doc);
    write_file(dir8 + "settings.toml", oss.str());
}
