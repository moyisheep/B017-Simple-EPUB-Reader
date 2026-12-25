#include "AppSettings.h"
#include <string>
#include <iostream>
#include <ctime>
#include "StateStore.h"   // C3：tabs/toc_state 迁出 TOML，落 State.db + GC

// 全局设置持久化：TOML（toml++ v3.4.0 单头，third_party/tomlpp/toml.hpp）。
// 结构沿用原 INI 的 section/键名（view/comic/typography/window/theme/statusbar）。
// TOML 为唯一配置源；旧 settings.ini 自动迁移链路已退役（legacy INI 引擎移除）。
// B7：平台守卫 / 宽路径收敛到 plat 适配层。

#include "../Core/SettingsFile.h"
#include "../Core/Breadcrumbs.h"   // S2：坏配置留档留痕（obs::crumb）
#include "../Platform/Platform.h"
#include <toml.hpp>

#include <algorithm>
#include <chrono>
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

    // C3：State.db 行格式（字段转义，避免路径中的制表/换行破坏分隔）。
    std::string esc_field(const std::string& s)
    {
        std::string o;
        o.reserve(s.size());
        for (char c : s) {
            switch (c) {
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            default: o += c;
            }
        }
        return o;
    }

    std::string unesc_field(const std::string& s)
    {
        std::string o;
        o.reserve(s.size());
        for (size_t i = 0; i < s.size(); ++i) {
            if (s[i] != '\\' || i + 1 >= s.size()) {
                o += s[i];
                continue;
            }
            const char n = s[++i];
            if (n == 'n') o += '\n';
            else if (n == 'r') o += '\r';
            else if (n == 't') o += '\t';
            else o += n;
        }
        return o;
    }

    std::vector<std::string> split_lines(const std::string& s)
    {
        std::vector<std::string> lines;
        size_t pos = 0;
        while (pos <= s.size()) {
            const size_t nl = s.find('\n', pos);
            lines.push_back(s.substr(pos, nl == std::string::npos ? std::string::npos
                                                                  : nl - pos));
            if (nl == std::string::npos) break;
            pos = nl + 1;
        }
        return lines;
    }

    // 每行：path \t spine \t offset_ratio \t last_active_us
    std::string serialize_tabs(const std::vector<TabSession>& tabs)
    {
        std::string out;
        for (const auto& ts : tabs) {
            if (ts.book_path.empty()) continue;
            char ratio[32] = {};
            std::snprintf(ratio, sizeof(ratio), "%.9g",
                          static_cast<double>(ts.offset_ratio));
            out += esc_field(ts.book_path);
            out += '\t';
            out += std::to_string(ts.spine_id);
            out += '\t';
            out += ratio;
            out += '\t';
            out += std::to_string(ts.last_active_us);
            out += '\n';
        }
        return out;
    }

    bool parse_tabs(const std::string& text, std::vector<TabSession>& out)
    {
        std::vector<TabSession> tabs;
        for (const auto& line : split_lines(text)) {
            if (line.empty()) continue;
            const size_t p1 = line.find('\t');
            if (p1 == std::string::npos) return false;
            const size_t p2 = line.find('\t', p1 + 1);
            if (p2 == std::string::npos) return false;
            const size_t p3 = line.find('\t', p2 + 1);
            if (p3 == std::string::npos) return false;
            TabSession ts;
            ts.book_path = unesc_field(line.substr(0, p1));
            ts.spine_id = std::atoi(line.substr(p1 + 1, p2 - p1 - 1).c_str());
            ts.offset_ratio = static_cast<float>(
                std::atof(line.substr(p2 + 1, p3 - p2 - 1).c_str()));
            ts.last_active_us = std::strtoll(line.substr(p3 + 1).c_str(), nullptr, 10);
            if (!ts.book_path.empty()) tabs.push_back(std::move(ts));
        }
        out = std::move(tabs);
        return true;
    }

    std::string serialize_ids(const std::vector<std::string>& ids)
    {
        std::string out;
        for (const auto& id : ids) {
            if (id.empty()) continue;
            out += esc_field(id);
            out += '\n';
        }
        return out;
    }

    std::vector<std::string> parse_ids(const std::string& text)
    {
        std::vector<std::string> ids;
        for (const auto& line : split_lines(text))
            if (!line.empty()) ids.push_back(unesc_field(line));
        return ids;
    }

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
        // 原子写：先落 .tmp 再 rename 覆盖，写一半崩溃不损坏 setting.toml
        const std::string tmp = path8 + ".tmp";
        FILE* f = plat::fopen_utf8(tmp.c_str(), "wb");
        if (!f) return false;
        const bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
        std::fclose(f);
        std::error_code ec;
        if (ok) std::filesystem::rename(plat::fs_path_from_utf8(tmp), plat::fs_path_from_utf8(path8), ec);
        if (ec) {
            std::error_code rm_ec;
            std::filesystem::remove(plat::fs_path_from_utf8(tmp), rm_ec);
            return false;
        }
        return ok;
    }

    // [statusbar] 键集：与 Constants.height kStatusItems 的 ini_key 一致（ASCII）
    // open_time = 开书四段耗时（解包/解析/排版/首帧）。C18（2026-12-23）起测量常开，
    // 只在本次开书真的闭合后才有值；没开过书时该段不渲染。
    // SIMP-75 删掉四个死键（Captain 裁决 3）：info / current / font_name / hover_text ——
    // 全仓没有任何渲染或写入点，只在键集里制造「勾了没反应」的假开关。
    const char* const kStatusKeys[] = {
        "page", "progress", "time", "font_size",
        "line_height", "doc_width", "zoom", "format", "encoding", "frame_rate", "render_speed",
        // C17（2026-12-23 用户裁定）：性能两段的「明细（均·高·低）」是独立开关。
        "perf_detail",
        "open_time",
        // 2026-12-22：新增的「第 N/M 节」字段必须登记，否则 status_item_visible 恒真、
        // 右键菜单里也没有它的开关——「有字段但不可控」。
        "section" };

    // background = "r,g,b" 字符串解析；夜间模式下沿用深色（与原逻辑一致）
    void apply_background(AppSettings& s, const std::string& bg)
    {
        int r = 0, g = 0, b = 0;
        char c1 = 0, c2 = 0;
        std::istringstream iss(bg);
        if ((iss >> r >> c1 >> g >> c2 >> b) && c1 == ',' && c2 == ',' && s.night_mode == 0)
            s.background_color = Color4F{ r / 255.0f, g / 255.0f, b / 255.0f, 1.0f };
    }

    // ---- 书内覆盖层（SIMP-29）：ReadingValues ↔ [books.<hash>] 表 ----
    // 键名与 [typography] 一致，同一份值在全局节与书节里长得一样，便于人工核对。
    // 全键写入（不做部分覆盖）：覆盖语义是「整份快照」，部分键会让“关掉自定义→
    // 再打开”出现半新半旧的值。

    void write_book_values(toml::table& t, const reading::ReadingValues& v)
    {
        t.insert_or_assign("font_size", v.font_size);
        t.insert_or_assign("line_height_x100", static_cast<int>(v.line_height * 100.0f + 0.5f));
        t.insert_or_assign("document_width", v.document_width);
        t.insert_or_assign("width_mode", v.width_mode);
        t.insert_or_assign("font_name", v.font_family);
        t.insert_or_assign("cjk_font_name", v.cjk_font);   // P2-d：书内覆盖也要持久化中文字体
        t.insert_or_assign("body_font_override", v.size_override ? 1 : 0);
        t.insert_or_assign("body_font_family_override", v.family_override ? 1 : 0);
        t.insert_or_assign("para_spacing_px", v.para_spacing_px);
        t.insert_or_assign("indent_em_x100", static_cast<int>(v.first_line_indent_em * 100.0f + 0.5f));
        t.insert_or_assign("justify", v.justify ? 1 : 0);
        t.insert_or_assign("cjk_latin_x100", static_cast<int>(v.cjk_latin_spacing_em * 100.0f + 0.5f));
        t.insert_or_assign("punct_compress", v.punct_compress ? 1 : 0);
        t.insert_or_assign("layout_mode", v.layout_mode);
        t.insert_or_assign("vertical", v.vertical ? 1 : 0);
        t.insert_or_assign("continuous", v.continuous ? 1 : 0);
        t.insert_or_assign("css_enabled", v.css_enabled ? 1 : 0);
    }

    // 读 [books.<hash>] 的值。这里刻意不用 value_or：它的形参是 T&&（右值引用），
    // 「默认值来自变量」时会报 C2664/C2672，连 int(x) 的显式临时量在 VS2019 上
    // 也照样红（实测 3 轮）。改用 optional 通道 value<T>()，默认值只是普通的
    // return 分支，不存在引用绑定问题。
    namespace book_toml {
        int read_int(const toml::table& t, const char* key, int fallback)
        {
            if (auto v = t[key].value<int>()) return static_cast<int>(*v);
            return fallback;
        }
        std::string read_str(const toml::table& t, const char* key, const std::string& fallback)
        {
            if (auto v = t[key].value<std::string>()) return *v;
            return fallback;
        }
        bool read_bool(const toml::table& t, const char* key, bool fallback)
        {
            if (auto v = t[key].value<int>()) return *v != 0;
            return fallback;
        }
        int quantize_x100(float v) { return static_cast<int>(v * 100.0f + 0.5f); }
    } // namespace book_toml

    reading::ReadingValues read_book_values(const toml::table& t, const reading::ReadingValues& def)
    {
        namespace bt = book_toml;
        reading::ReadingValues v = def;
        v.font_size = std::clamp(bt::read_int(t, "font_size", def.font_size), 8, 72);
        v.line_height =
            std::clamp(bt::read_int(t, "line_height_x100", bt::quantize_x100(def.line_height)) /
                           100.0f,
                       1.0f, 3.0f);
        v.document_width = std::clamp(bt::read_int(t, "document_width", def.document_width), 300, 2000);
        v.width_mode = bt::read_int(t, "width_mode", def.width_mode) ? 1 : 0;
        v.font_family = bt::read_str(t, "font_name", def.font_family);
        v.cjk_font = bt::read_str(t, "cjk_font_name", def.cjk_font);   // P2-d
        v.size_override = bt::read_bool(t, "body_font_override", def.size_override);
        v.family_override = bt::read_bool(t, "body_font_family_override", def.family_override);
        v.para_spacing_px = bt::read_int(t, "para_spacing_px", def.para_spacing_px);
        v.first_line_indent_em =
            bt::read_int(t, "indent_em_x100", bt::quantize_x100(def.first_line_indent_em)) / 100.0f;
        v.justify = bt::read_bool(t, "justify", def.justify);
        v.cjk_latin_spacing_em =
            bt::read_int(t, "cjk_latin_x100", bt::quantize_x100(def.cjk_latin_spacing_em)) / 100.0f;
        v.punct_compress = bt::read_bool(t, "punct_compress", def.punct_compress);
        v.layout_mode = std::clamp(bt::read_int(t, "layout_mode", def.layout_mode), 0, 3);
        v.vertical = bt::read_bool(t, "vertical", def.vertical);
        v.continuous = bt::read_bool(t, "continuous", def.continuous);
        v.css_enabled = bt::read_bool(t, "css_enabled", def.css_enabled);
        return v;
    }

    // ---- TOML 引擎：全量建表 / 类型化读取 ----
    // toml++ v3.4.0 的 node_view 不支持直接 = 赋值；用 table::insert_or_assign 显式建键。

    toml::table build_doc(const AppSettings& s)
    {
        toml::table doc;

        toml::table view;
        // 阶段 E：night_mode 不再持久化——其为 dark 主题别名，运行期唯一真源为
        // theme::is_dark()（token 亮度派生）。load 段仍读取旧配置一次性迁移 theme_id。
        view.insert_or_assign("page_mode", s.page_mode);
        view.insert_or_assign("width_mode", s.width_mode);
        view.insert_or_assign("ui_lang", s.ui_lang);
        view.insert_or_assign("enable_css", s.enableCSS ? 1 : 0);
        view.insert_or_assign("enable_epub_fonts", s.enableEPUBFonts ? 1 : 0);
        view.insert_or_assign("enable_global_css", s.enableGlobalCSS ? 1 : 0);
        view.insert_or_assign("enable_scroll_animation", s.enableScrollAnimation ? 1 : 0);
        view.insert_or_assign("enable_hover_preview", s.enableHoverPreview ? 1 : 0);
        view.insert_or_assign("tooltip_ctrl_hover", s.tooltipCtrlHover ? 1 : 0);
        view.insert_or_assign("tooltip_delay_ms", s.tooltip_delay_ms);
        view.insert_or_assign("enable_click_preview", s.enableClickPreview ? 1 : 0);
        view.insert_or_assign("enable_custom_font", s.enableCustomFont ? 1 : 0);
        view.insert_or_assign("enable_font_realtime_preview", s.enableFontRealtimePreview ? 1 : 0);
        view.insert_or_assign("display_toc", s.displayTOC ? 1 : 0);
        view.insert_or_assign("display_statusbar", s.displayStatusBar ? 1 : 0);
        view.insert_or_assign("display_menubar", s.displayMenuBar ? 1 : 0);
        view.insert_or_assign("display_scrollbar", s.displayScrollBar ? 1 : 0);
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
        typ.insert_or_assign("body_margin_px", s.body_margin_px);
        typ.insert_or_assign("document_width", s.document_width);
        typ.insert_or_assign("tooltip_width", s.tooltip_width);
        typ.insert_or_assign("font_name", s.font_name);
        typ.insert_or_assign("cjk_font_name", s.cjk_font_name);
        {
            std::ostringstream bg;
            bg << static_cast<int>(s.background_color.r * 255.0f + 0.5f) << ','
               << static_cast<int>(s.background_color.g * 255.0f + 0.5f) << ','
               << static_cast<int>(s.background_color.b * 255.0f + 0.5f);
            typ.insert_or_assign("background", bg.str());
        }
        typ.insert_or_assign("para_spacing_px", s.paragraph_spacing_px);
        typ.insert_or_assign("indent_em_x100", static_cast<int>(s.first_line_indent_em * 100.0f + 0.5f));
        typ.insert_or_assign("cjk_latin_x100",
                             static_cast<int>(s.cjk_latin_spacing_em * 100.0f + 0.5f));
        typ.insert_or_assign("punct_compress", s.punct_compress ? 1 : 0);
        typ.insert_or_assign("justify", s.text_align_justify ? 1 : 0);
        typ.insert_or_assign("body_font_override", s.body_font_override ? 1 : 0);
        typ.insert_or_assign("body_font_family_override", s.body_font_family_override ? 1 : 0);
        doc.insert_or_assign("typography", std::move(typ));

        // N3：自定义背景图（[background] 段；与 [typography] background 纯色键并存不冲突）
        toml::table background;
        background.insert_or_assign("image_path", s.bg_image_path);
        background.insert_or_assign("mode", s.bg_image_mode);
        background.insert_or_assign("dim_x100", static_cast<int>(s.bg_image_dim * 100.0f + 0.5f));
        doc.insert_or_assign("background", std::move(background));

        // 字体查找目录（原随包部署的 fonts.conf 折进配置；见 [fonts] 注释）。
        toml::table fonts;
        toml::array font_dirs;
        for (const auto& d : s.font_dirs) font_dirs.push_back(d);
        fonts.insert_or_assign("dirs", std::move(font_dirs));
        fonts.insert_or_assign("cache_dir", s.font_cache_dir);
        doc.insert_or_assign("fonts", std::move(fonts));

        // [display]：界面缩放倍率（0 = 跟随系统；100/125/150/175/200 = 替换系统缩放）。
        toml::table display;
        display.insert_or_assign("ui_scale", s.ui_scale);
        display.insert_or_assign("image_dim", s.image_dim);
        // SIMP-123：界面（UI）字体族（空串 = 自动/平台默认）。
        display.insert_or_assign("ui_font_family", s.ui_font_family);
        doc.insert_or_assign("display", std::move(display));

        toml::table window;
        window.insert_or_assign("x", s.win_x);
        window.insert_or_assign("y", s.win_y);
        window.insert_or_assign("w", s.win_w);
        window.insert_or_assign("h", s.win_h);
        window.insert_or_assign("maximized", s.win_maximized ? 1 : 0);
        window.insert_or_assign("fullscreen", s.win_fullscreen ? 1 : 0);
        doc.insert_or_assign("window", std::move(window));

        toml::table theme;
        theme.insert_or_assign("theme_id", s.theme_id);
        // F7：主题模式 + 自定义三色（hex 字符串，空=未设置）。
        theme.insert_or_assign("mode", s.theme_mode);
        theme.insert_or_assign("custom_bg", s.custom_bg);
        theme.insert_or_assign("custom_fg", s.custom_fg);
        theme.insert_or_assign("custom_accent", s.custom_accent);
        doc.insert_or_assign("theme", std::move(theme));

        // F12：最近打开 MRU（最近在前；去重保序）。
        toml::array mruArray;
        for (const auto& p : s.mru) mruArray.emplace_back(p);
        doc.insert_or_assign("mru", std::move(mruArray));
        doc.insert_or_assign("mru_max", s.mru_max);

        toml::table statusbar;
        statusbar.insert_or_assign("schema", s.statusbar_schema);
        for (const char* k : kStatusKeys) {
            // 缺键时必须用与 status_item_visible 同一个默认（C17 起默认全开），否则
            // 「没写过 setting.toml」与「写过但缺这个键」两侧口径分叉：
            // 保存写成 1、读回来变可见，而内存里的默认是不可见。2026-12-23 test_settings_toml
            // 的 ROUNDTRIP 就是被 time/doc_width/zoom/frame_rate 这四条拖红的。
            const auto it = s.statusbar_items.find(k);
            const bool on = (it == s.statusbar_items.end())
                                ? !AppSettings::status_item_default_off(k)
                                : (it->second != 0);
            statusbar.insert_or_assign(k, on ? 1 : 0);
        }
        doc.insert_or_assign("statusbar", std::move(statusbar));

        // C3：[tabs]/[toc_state] 不再写入 TOML（迁 State.db；旧键在下次保存时消失）。

        // E4：[keys] 快捷键自定义（用户改动必须回写，否则 save_global 抹掉）
        toml::table keysTable;
        for (const auto& [k, v] : s.keys)
            keysTable.insert_or_assign(k, v);
        doc.insert_or_assign("keys", std::move(keysTable));

        // B3：[session] 会话恢复开关（退出快照在 State.db，此处仅控制启动是否恢复）
        toml::table session;
        session.insert_or_assign("restore_last_tabs", s.restore_last_tabs ? 1 : 0);
        // S-2：多标签页总开关（缺省 0 = 关闭）
        session.insert_or_assign("enable_tabs", s.enable_tabs ? 1 : 0);
        doc.insert_or_assign("session", std::move(session));

        // P5：[storage] 自定义数据保存位置（空串 = 默认文档目录下 appName/data）
        toml::table storage;
        storage.insert_or_assign("data_dir", s.data_dir);
        doc.insert_or_assign("storage", std::move(storage));

        // 启动自动续读总开关 + P1 默认阅读模式初始值（[general]）
        toml::table general;
        general.insert_or_assign("remember_last_file", s.remember_last_file ? 1 : 0);
        general.insert_or_assign("default_layout_mode", std::clamp(s.default_layout_mode, 0, 3));
        general.insert_or_assign("default_continuous", s.default_continuous ? 1 : 0);
        doc.insert_or_assign("general", std::move(general));

        // E1：[reading_view] 阅读视图三模式（与 Render 层 ReadingViewPrefs 同节同键）
        toml::table rview;
        rview.insert_or_assign("layout_mode", std::clamp(s.reading_layout_mode, 0, 3));
        rview.insert_or_assign("two_page", s.reading_two_page ? 1 : 0);
        rview.insert_or_assign("vertical", s.reading_vertical ? 1 : 0);
        rview.insert_or_assign("fxl_dual", s.reading_fxl_dual ? 1 : 0);
        rview.insert_or_assign("continuous", s.reading_continuous ? 1 : 0);
        doc.insert_or_assign("reading_view", std::move(rview));

        // SIMP-29 书内覆盖层：[books.<书hash>] 一节一册。整份写（含 use_custom=0 的
        // 项）：用户可能只是临时切回全局，值留着下次一键再开。真正的残留清理由
        // prune_book_overrides 按「书文件是否还在」负责。
        if (!s.book_overrides.empty()) {
            toml::table books;
            for (const auto& entry : s.book_overrides) {
                toml::table one;
                one.insert_or_assign("use_custom", entry.second.use_custom ? 1 : 0);
                one.insert_or_assign("path", entry.second.book_path);
                write_book_values(one, entry.second.values);
                books.insert_or_assign(entry.first, std::move(one));
            }
            doc.insert_or_assign("books", std::move(books));
        }

        return doc;
    }

    void apply_doc(AppSettings& s, const toml::table& doc)
    {
        const auto view = doc["view"];
        s.night_mode = view["night_mode"].value_or<int>(0);
        s.page_mode = view["page_mode"].value_or<int>(0);
        s.width_mode = view["width_mode"].value_or<int>(1);
        s.ui_lang = view["ui_lang"].value_or<int>(0);
        s.enableCSS                 = view["enable_css"].value_or<int>(1) != 0;
        s.enableEPUBFonts           = view["enable_epub_fonts"].value_or<int>(1) != 0;
        s.enableGlobalCSS           = view["enable_global_css"].value_or<int>(1) != 0;
        s.enableScrollAnimation     = view["enable_scroll_animation"].value_or<int>(1) != 0;
        s.enableHoverPreview        = view["enable_hover_preview"].value_or<int>(1) != 0;
        s.tooltipCtrlHover          = view["tooltip_ctrl_hover"].value_or<int>(1) != 0;
        s.tooltip_delay_ms          = std::clamp(view["tooltip_delay_ms"].value_or<int>(300), 0, 2000);
        s.enableClickPreview        = view["enable_click_preview"].value_or<int>(1) != 0;
        s.enableCustomFont          = view["enable_custom_font"].value_or<int>(0) != 0;
        s.enableFontRealtimePreview = view["enable_font_realtime_preview"].value_or<int>(1) != 0;
        s.displayTOC                = view["display_toc"].value_or<int>(1) != 0;
        s.displayStatusBar          = view["display_statusbar"].value_or<int>(1) != 0;
        s.displayMenuBar            = view["display_menubar"].value_or<int>(1) != 0;
        s.displayScrollBar          = view["display_scrollbar"].value_or<int>(1) != 0;
        s.displayFrameRate          = view["display_frame_rate"].value_or<int>(1) != 0;
        s.autoscroll_px             = view["autoscroll_px"].value_or<int>(0);
        if (s.night_mode) {
            s.background_color = Color4F{ 0.118f, 0.118f, 0.118f, 1.0f };
        }

        const auto comic = doc["comic"];
        s.comic_rtl = comic["rtl"].value_or<int>(0) != 0;
        s.comic_fit_width = comic["fit_width"].value_or<int>(1) != 0;

        const auto typ = doc["typography"];
        s.font_size      = std::clamp(typ["font_size"].value_or<int>(16), 8, 72);
        s.line_height    = std::clamp(typ["line_height_x100"].value_or<int>(170) / 100.0f, 1.0f, 3.0f);
        // 缺键 = 16px（旧硬编码值）：老 setting.toml 没有这个键，版式必须与改前一致。
        s.body_margin_px = std::clamp(typ["body_margin_px"].value_or<int>(16), 0, 64);
        s.document_width = std::clamp(typ["document_width"].value_or<int>(600), 300, 2000);
        s.tooltip_width  = std::clamp(typ["tooltip_width"].value_or<int>(500), 200, 2000);   // P3-g：钳制与 UI 侧同口径
        s.font_name      = typ["font_name"].value_or<std::string>("Georgia");
        s.cjk_font_name  = typ["cjk_font_name"].value_or<std::string>("Microsoft YaHei");
        apply_background(s, typ["background"].value_or<std::string>(""));
        s.paragraph_spacing_px  = std::clamp(typ["para_spacing_px"].value_or<int>(0), 0, 40);   // P3-g：同 UI 侧 HostSettings.cpp:361
        s.first_line_indent_em  = std::clamp(typ["indent_em_x100"].value_or<int>(200) / 100.0f, 0.0f, 4.0f);   // P3-g：同 UI 侧 :348
        s.cjk_latin_spacing_em  = std::clamp(typ["cjk_latin_x100"].value_or<int>(0) / 100.0f, 0.0f, 0.5f);   // P3-g：同 UI 侧 :354
        // 缺键 = 默认开（旧 setting.toml 没有这个键，观感必须与挤压上线后一致）。
        s.punct_compress        = typ["punct_compress"].value_or<int>(1) != 0;
        s.text_align_justify    = typ["justify"].value_or<int>(0) != 0;
        s.body_font_override        = typ["body_font_override"].value_or<int>(0) != 0;
        s.body_font_family_override = typ["body_font_family_override"].value_or<int>(0) != 0;

        // N3：自定义背景图（模式钳制 0..2；压暗系数 0..100%；空路径 = 无图）
        const auto bg = doc["background"];
        s.bg_image_path = bg["image_path"].value_or<std::string>("");
        s.bg_image_mode = std::clamp(bg["mode"].value_or<int>(0), 0, 2);
        s.bg_image_dim = std::clamp(bg["dim_x100"].value_or<int>(60), 0, 100) / 100.0f;

        // 字体查找目录（[fonts]）：缺键保留默认系统字体目录；显式空数组表示不添加。
        const auto fonts = doc["fonts"];
        if (auto arr = fonts["dirs"].as_array()) {
            std::vector<std::string> dirs;
            for (const auto& v : *arr) {
                if (auto d = v.value<std::string>()) dirs.push_back(*d);
            }
            s.font_dirs = std::move(dirs);
        }
        if (auto cd = fonts["cache_dir"].value<std::string>()) s.font_cache_dir = *cd;

        // [display]：界面缩放。非法值回落「跟随系统」，绝不留下会让 1px 变 0 的值。
        const auto display = doc["display"];
        {
            const int raw = display["ui_scale"].value_or<int>(0);
            const bool known = raw == 0 || raw == 100 || raw == 125 || raw == 150 ||
                               raw == 175 || raw == 200;
            s.ui_scale = known ? raw : 0;
        }

        // [display] image_dim：夜间图片亮度档位（0 原样 / 1 调暗 / 2 更暗），越界回落默认「调暗」。
        s.image_dim = std::clamp(display["image_dim"].value_or<int>(1), 0, 2);
        // [display] ui_font_family：界面（UI）字体族；缺键/空串 = 自动（平台默认）。
        s.ui_font_family = display["ui_font_family"].value_or<std::string>("");

        const auto window = doc["window"];
        s.win_x = window["x"].value_or<int>(-1);
        s.win_y = window["y"].value_or<int>(-1);
        s.win_w = window["w"].value_or<int>(-1);
        s.win_h = window["h"].value_or<int>(-1);
        s.win_maximized = window["maximized"].value_or<int>(0) != 0;
        s.win_fullscreen = window["fullscreen"].value_or<int>(0) != 0;

        const auto theme = doc["theme"];
        s.theme_id = theme["theme_id"].value_or<int>(-1);
        if (s.theme_id < 0) s.theme_id = (s.night_mode ? 2 : 0);
        s.theme_id = std::clamp(s.theme_id, 0, 4);   // 预设上界 CONTRAST；越界值不得留在内存里驱动后续 apply
        // F7：主题模式（0 手动 / 1 跟随系统 / 2 自定义）与自定义三色。
        // 新装/旧配置没有 [theme] mode 时默认「跟随系统深浅色」（设计系统 v2 裁决：
        // 首次启动不能把暗色用户闪瞎）。写过这个键的用户保持原值。
        s.theme_mode = std::clamp(theme["mode"].value_or<int>(1), 0, 2);
        s.custom_bg = theme["custom_bg"].value_or<std::string>("");
        s.custom_fg = theme["custom_fg"].value_or<std::string>("");
        s.custom_accent = theme["custom_accent"].value_or<std::string>("");

        // F12：MRU 数组（去空、保序；容量在 mru_store 层裁剪）。
        s.mru.clear();
        if (const auto* arr = doc["mru"].as_array())
            for (const auto& e : *arr) {
                if (auto v = e.value<std::string>(); v && !v->empty()) s.mru.push_back(*v);
            }
        s.mru_max = std::clamp(doc["mru_max"].value_or<int>(10), 1, 30);

        const auto statusbar = doc["statusbar"];
        // C17 迁移（2026-12-23）：2026-12-22 那版 save_doc 把 16 个键全部写进 [statusbar]，
        // 六个字段被写成显式 0——那是默认值，不是用户的选择。缺 schema 键 = 旧文件 ⇒ 把这
        // 几项的显式 0 翻成 1（用户真正点过的取舍也会被翻一次，代价可接受）；有 schema 的
        // 文件一律不动。每次保存都落 schema=2，迁移只可能发生一次。
        const int schema = statusbar["schema"].value_or<int>(0);
        const bool migrate = schema < 2;
        s.statusbar_schema = 2;
        s.statusbar_items.clear();
        for (const char* k : kStatusKeys)
            // 文件里没记录时用与 status_item_visible 相同的默认（C17 起默认全开），
            // 否则「没写过 setting.toml」与「写过但没这个键」两侧口径会分叉。
            s.statusbar_items[k] = statusbar[k].value_or<int>(
                                       AppSettings::status_item_default_off(k) ? 0 : 1) ? 1 : 0;
        if (migrate) {
            static const char* const kC17Fields[] = { "frame_rate", "render_speed", "zoom",
                                                      "doc_width", "encoding", "time",
                                                      "perf_detail", "open_time" };
            for (const char* k : kC17Fields) {
                if (statusbar[k].value_or<int>(1) != 0) continue;   // 只翻文件里显式写的 0
                if (auto it = s.statusbar_items.find(k); it != s.statusbar_items.end())
                    it->second = 1;
            }
        }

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

        // A2：[toc_state] 按书目录展开节点（键=书路径哈希串，值=id 数组）
        s.toc_state.clear();
        if (const auto* kv = doc["toc_state"].as_table())
        {
            for (const auto& [k, v] : *kv)
            {
                if (const auto* arr = v.as_array()) {
                    std::vector<std::string> ids;
                    for (const auto& e : *arr)
                        if (auto sv = e.value<std::string>(); sv && !sv->empty())
                            ids.push_back(*sv);
                    s.toc_state[std::string(k.str())] = std::move(ids);
                }
            }
        }

        // B3：[session] 会话恢复开关（缺省 0 = 不恢复上次标签）
        const auto session = doc["session"];
        s.restore_last_tabs = session["restore_last_tabs"].value_or<int>(0) != 0;
        // S-2：多标签页总开关（缺省 0 = 关闭，单标签模式）
        s.enable_tabs = session["enable_tabs"].value_or<int>(0) != 0;

        // P5：[storage] 自定义数据保存位置（缺省空串 = 默认目录）
        const auto storage = doc["storage"];
        s.data_dir = storage["data_dir"].value_or<std::string>("");

        // 启动自动续读总开关（缺省开）
        const auto general = doc["general"];
        s.remember_last_file = general["remember_last_file"].value_or<int>(1) != 0;

        // P1：默认阅读模式初始值来源。先写入镜像，随后显式 [reading_view] 键覆盖；
        // 已有用户的选择保持原样，新装/缺键用户得到这里的默认值。
        s.default_layout_mode = std::clamp(general["default_layout_mode"].value_or<int>(0), 0, 3);
        s.default_continuous = general["default_continuous"].value_or<int>(0) != 0;
        s.reading_layout_mode = s.default_layout_mode;
        s.reading_continuous = s.default_continuous;
        s.reading_two_page = (s.reading_layout_mode != 0);   // A2 镜像同步

        // E1：[reading_view] 阅读视图三模式（缺省 双页/竖排关、FXL 联动开）
        const auto rview = doc["reading_view"];
        const bool explicitTwoPage = rview["two_page"].as_integer() != nullptr;
        if (auto tv = rview["two_page"].as_integer())
            s.reading_two_page = tv->get() != 0;
        s.reading_vertical = rview["vertical"].value_or<int>(0) != 0;
        s.reading_fxl_dual = rview["fxl_dual"].value_or<int>(1) != 0;
        if (auto lm = rview["layout_mode"].as_integer())
            s.reading_layout_mode = std::clamp(static_cast<int>(lm->get()), 0, 3);
        // 分页设计 B：continuous 键缺失（旧文件）不改写镜像，权威归并在
        // ReadingViewPrefs::load 的 A2 分支（由 [view] page_mode 派生）。
        if (auto cv = rview["continuous"].as_integer())
            s.reading_continuous = cv->get() != 0;
        // layout_mode 键缺失（旧文件）时不改写镜像：权威归并在 ReadingViewPrefs::load
        // 的 legacy 分支（A2 §3.1），避免两处口径不一致。
        // A2 镜像：无显式 two_page 键时由最终 layout_mode 派生，防 save_global 写回矛盾值。
        if (!explicitTwoPage) s.reading_two_page = (s.reading_layout_mode != 0);

        // SIMP-29：[books.<书hash>] 书内覆盖层。旧 setting.toml 没有这一节 →
        // 覆盖集为空，全部书照旧跟随全局（值不漂）。
        s.book_overrides.clear();
        if (const auto* books = doc["books"].as_table())
        {
            const reading::ReadingValues def = s.reading_values();
            for (const auto& [hashKey, node] : *books)
            {
                const auto* one = node.as_table();
                if (!one) continue;
                reading::BookOverride ov;
                ov.use_custom = (*one)["use_custom"].value_or<int>(0) != 0;
                ov.book_path = (*one)["path"].value_or<std::string>("");
                ov.values = read_book_values(*one, def);
                s.book_overrides[std::string(hashKey.str())] = std::move(ov);
            }
        }
    }


    // 旧名 settings.toml → 新名 setting.toml 一次性迁移（配置统一到单个文件）。
    // 只改名不合并：旧文件即完整配置源；改名失败时保留旧文件，读侧仍能回退读到内容。
    void migrate_legacy_settings_file(const std::string& dir8)
    {
        const std::string cur = dir8 + srpaths::kSettingsFileName;
        const std::string legacy = dir8 + srpaths::kLegacySettingsFileName;
        const bool has_cur = fs::exists(plat::fs_path_from_utf8(cur));
        const bool has_legacy = fs::exists(plat::fs_path_from_utf8(legacy));
        if (has_cur || !has_legacy) return;
        std::error_code ec;
        fs::rename(plat::fs_path_from_utf8(legacy), plat::fs_path_from_utf8(cur), ec);
        if (ec) {
            // 改名失败（占用/权限）：退化为复制，旧文件保留，读取仍可用。
            ec.clear();
            fs::copy_file(plat::fs_path_from_utf8(legacy), plat::fs_path_from_utf8(cur),
                          fs::copy_options::none, ec);
        }
    }

    // S2：坏设置留档。解析失败时把文件改名成 setting.toml.bad-<微秒时间戳>，
    // 让「回默认」不销毁原始内容（前一天那种「设置全丢且无痕」就是原地留着又被
    // 下一次 save_global 覆盖掉的）。改名失败退化为复制；两者都失败才只剩日志。
    std::string quarantine_settings_file(const std::string& file8, const char* why)
    {
        const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                            std::chrono::system_clock::now().time_since_epoch()).count();
        const std::string kept8 = file8 + ".bad-" + std::to_string(us);
        std::error_code ec;
        const auto src = plat::fs_path_from_utf8(file8);
        const auto dst = plat::fs_path_from_utf8(kept8);
        fs::rename(src, dst, ec);
        bool moved = !ec;
        if (!moved) {
            ec.clear();
            fs::copy_file(src, dst, fs::copy_options::none, ec);
            moved = !ec;
        }
        const std::string kept_name =
            moved ? kept8.substr(kept8.find_last_of("/\\") + 1) : std::string();
        std::fprintf(stderr, "[settings] parse failed (%s); defaults used, bad file -> %s\n",
                     why ? why : "unknown", moved ? kept8.c_str() : "<quarantine failed>");
        obs::crumb("settings", std::string("corrupt config quarantined: ") +
                                   (moved ? kept_name : std::string("failed")));
        return kept_name;
    }

} // anonymous namespace

namespace {



// 逐键比类型：只在**两边都存在**的键上比，值域键（用户自定义的 color 等字符串）
// 不会误报，因为规范文档里它们同样是字符串。
void collect_type_mismatches(const toml::table& canonical, const toml::table& actual,
                             const std::string& prefix, std::vector<std::string>& out)
{
    for (const auto& [key, node] : canonical) {
        const auto it = actual.find(key);
        if (it == actual.end()) continue;
        const std::string path = prefix.empty() ? std::string(key.str())
                                                : prefix + "." + std::string(key.str());
        const toml::node& got = it->second;
        if (node.is_table() && got.is_table()) {
            collect_type_mismatches(*node.as_table(), *got.as_table(), path, out);
            continue;
        }
        if (node.type() != got.type()) out.push_back(path);
    }
}

} // anonymous namespace

void AppSettings::load_global()
{
    const std::string dir8 = settings_dir8();
    std::error_code ec;
    fs::create_directories(plat::fs_path_from_utf8(dir8), ec);
    const std::string toml_file8 = dir8 + srpaths::kSettingsFileName;
    migrate_legacy_settings_file(dir8);

    toml::table doc;
    bool have_doc = false;

    // TOML 为唯一配置源；旧 settings.ini 不再自动迁移（legacy INI 链路已退役）。
    std::string text;
    if (fs::exists(plat::fs_path_from_utf8(toml_file8)) && read_file(toml_file8, text)) {
        try {
            doc = toml::parse(text);
            have_doc = true;
        }
        catch (const std::exception& e) {
            // S2：配置损坏 → 回默认 + 坏文件改名留档 + 留痕。此前只回默认、把文件原样
            // 留在原地：下一次 save_global 会用它覆盖，坏内容连同人工修复的机会一起消失，
            // 表现为「设置全丢」而日志里一个字都没有。
            // 两条线各自实现过留档，终态只保留「改名」这一套（quarantine_settings_file）：
            // 改名后 save_global 不会把坏内容覆盖回去；复制方案会留下原文件，下一次保存
            // 又把坏内容覆盖成默认值，等于证据消失。留档名与恢复标志由它返回给上层。
            settingsArchiveName = quarantine_settings_file(toml_file8, e.what());
            settingsRecovered = !settingsArchiveName.empty();
            std::cerr << "[settings] parse failed: " << e.what()
                      << " | archived=" << settingsArchiveName
                      << " | started with defaults\n";
        }
    }

    apply_doc(*this, doc);
    // S2：类型错（值不是我们期望的标量类型）逐项回落为默认值，并留一条痕。
    // 做法是把用户文档与「默认配置的规范文档」逐键比类型，键路径写进日志。
    {
        const toml::table canonical = build_doc(AppSettings{});
        std::vector<std::string> mismatches;
        collect_type_mismatches(canonical, doc, std::string(), mismatches);
        if (!mismatches.empty()) {
            settingsTypeMismatches = mismatches;
            std::cerr << "[settings] type mismatch (fell back to default):";
            for (const auto& key : mismatches) std::cerr << " " << key;
            std::cerr << "\n";
        }
    }

    // SIMP-29：书已删掉 → 覆盖项不残留（下次 save_global 时从磁盘消失）。
    if (const std::size_t dropped = prune_book_overrides(); dropped > 0) {
        std::fprintf(stderr, "[settings] pruned %zu stale book override(s)\n", dropped);
    }
    // 全局默认的权威副本 = 刚从磁盘读到的排版字段（此刻字段镜像就是全局值）。
    global_values = reading_values();
    book_layer_active = false;

    // C3：State.db 为 tabs/toc_state 权威；TOML 旧键仅作一次性迁移源。
    auto& store = ui_portable::StateStore::get();
    std::string tabsText;
    if (store.get("tabs", tabsText)) {
        std::vector<TabSession> loaded;
        if (parse_tabs(tabsText, loaded)) tabs = std::move(loaded);
    } else if (!tabs.empty()) {
        store.put("tabs", serialize_tabs(tabs));
    }
    std::map<std::string, std::vector<std::string>> tocFromDb;
    store.for_each_prefix("toc/", [&](const std::string& key, const std::string& val) {
        tocFromDb[key.substr(4)] = parse_ids(val);
    });
    if (!tocFromDb.empty()) {
        toc_state = std::move(tocFromDb);
    } else if (!toc_state.empty()) {
        for (const auto& [k, ids] : toc_state)
            store.put("toc/" + k, serialize_ids(ids));
    }
}

void AppSettings::save_global(bool includeState)
{
    const std::string dir8 = settings_dir8();
    std::error_code ec;
    fs::create_directories(plat::fs_path_from_utf8(dir8), ec);

    // SIMP-29 书内覆盖层：落盘只写全局默认。覆盖生效期间字段镜像装的是这一本书
    // 的值，直接 build_doc 会把「本书的自定义」写成全局默认（下次开别的书就串味）。
    // 这里临时换回 global_values，写完再换回来，字段镜像对 UI 保持不变。
    const bool layerWasActive = book_layer_active;
    reading::ReadingValues mirror;
    if (layerWasActive) {
        mirror = reading_values();
        write_values(global_values);
    }

    const toml::table doc = build_doc(*this);
    std::ostringstream oss;
    oss << toml::default_formatter(doc);
    write_file(dir8 + srpaths::kSettingsFileName, oss.str());

    if (layerWasActive) write_values(mirror);

    if (!includeState) return;
    // C3：状态写 State.db；toc_state 只保留最新 64 本（与宿主内存上限一致）。
    auto& store = ui_portable::StateStore::get();
    store.put("tabs", serialize_tabs(tabs));
    for (const auto& [k, ids] : toc_state)
        store.put("toc/" + k, serialize_ids(ids));
    store.prune_prefix("toc/", 64);
}

void AppSettings::mergeLegacySettings(const LegacySettingsV1& legacy)
{
    const std::string dir8 = settings_dir8();
    std::error_code ec;
    fs::create_directories(plat::fs_path_from_utf8(dir8), ec);
    const std::string toml_file8 = dir8 + srpaths::kSettingsFileName;
    migrate_legacy_settings_file(dir8);

    toml::table doc;
    std::string text;
    if (fs::exists(plat::fs_path_from_utf8(toml_file8), ec) && read_file(toml_file8, text)) {
        try {
            doc = toml::parse(text);
        }
        catch (const std::exception&) {
            doc = toml::table{};   // 配置损坏：不覆盖文件，仅按缺省并入
        }
    }

    // 九开关映射：TOML 键 → 旧库值 → 当前 g_cfg 字段。
    struct Entry { const char* key; bool legacy; bool* dst; };
    const Entry entries[] = {
        {"enable_epub_fonts",            legacy.enableEPUBFonts,            &enableEPUBFonts},
        {"enable_scroll_animation",      legacy.enableScrollAnimation,      &enableScrollAnimation},
        {"enable_hover_preview",         legacy.enableHoverPreview,         &enableHoverPreview},
        {"enable_click_preview",         legacy.enableClickPreview,         &enableClickPreview},
        {"enable_font_realtime_preview", legacy.enableFontRealtimePreview, &enableFontRealtimePreview},
        {"display_toc",                  legacy.displayTOC,                 &displayTOC},
        {"display_statusbar",            legacy.displayStatusBar,           &displayStatusBar},
        {"display_scrollbar",            legacy.displayScrollBar,           &displayScrollBar},
        {"display_frame_rate",           legacy.displayFrameRate,           &displayFrameRate},
    };

    const toml::table* view = doc["view"].as_table();
    for (const auto& e : entries) {
        // TOML 已显式记录该键 → 保留现有 g_cfg 值与文件值，不覆盖。
        if (view && view->contains(e.key)) continue;
        *e.dst = e.legacy;
    }
    save_global();   // 从 g_cfg 全量重建落盘（其余段不丢）
}

// ---- SIMP-29：阅读状态值的唯一映射点 ----
// 全仓只有这里把 AppSettings 的散装字段翻成 reading::ReadingValues。排版、
// 缓存指纹、书内覆盖、测试都走同一个出口，任何字段漏映射都会在
// test_reading_state 的「字段全覆盖」断言里立刻红。
reading::ReadingValues AppSettings::reading_values() const
{
    reading::ReadingValues v;
    v.font_size = std::clamp(font_size, 8, 72);
    v.line_height = std::clamp(line_height, 1.0f, 3.0f);
    v.document_width = std::clamp(document_width, 300, 2000);
    v.width_mode = width_mode ? 1 : 0;
    v.font_family = font_name;
    v.cjk_font = cjk_font_name;
    v.size_override = body_font_override;
    v.family_override = body_font_family_override;
    v.para_spacing_px = std::max(0, paragraph_spacing_px);
    v.first_line_indent_em = std::max(0.0f, first_line_indent_em);
    v.justify = text_align_justify;
    v.cjk_latin_spacing_em = std::max(0.0f, cjk_latin_spacing_em);
    v.punct_compress = punct_compress;
    v.theme_id = std::clamp(theme_id, 0, 4);
    v.layout_mode = std::clamp(reading_layout_mode, 0, 3);
    v.vertical = reading_vertical;
    v.continuous = reading_continuous;
    v.ui_scale = ui_scale;
    v.css_enabled = enableCSS;
    return v;
}

void AppSettings::write_values(const reading::ReadingValues& v)
{
    font_size = std::clamp(v.font_size, 8, 72);
    line_height = std::clamp(v.line_height, 1.0f, 3.0f);
    document_width = std::clamp(v.document_width, 300, 2000);
    width_mode = v.width_mode ? 1 : 0;
    font_name = v.font_family;
    cjk_font_name = v.cjk_font;   // P2-d（审阅第 2 轮）：reading_values() 读它，反向也要写——
    body_font_override = v.size_override;
    body_font_family_override = v.family_override;
    paragraph_spacing_px = std::max(0, v.para_spacing_px);
    first_line_indent_em = std::max(0.0f, v.first_line_indent_em);
    text_align_justify = v.justify;
    cjk_latin_spacing_em = std::max(0.0f, v.cjk_latin_spacing_em);
    punct_compress = v.punct_compress;
    theme_id = std::clamp(v.theme_id, 0, 4);
    // layout_mode/vertical/continuous 的权威在每标签 ReadingViewPrefs，
    // 这里只写镜像（与既有 reading_prefs_reload 口径一致）。
    reading_layout_mode = std::clamp(v.layout_mode, 0, 3);
    reading_vertical = v.vertical;
    reading_continuous = v.continuous;
    ui_scale = v.ui_scale;
    enableCSS = v.css_enabled;
}

std::size_t AppSettings::prune_book_overrides(const std::function<bool(const std::string&)>& exists)
{
    // 残留判据：覆盖项的 path 已经不在磁盘上 → 它的 book_key（含 size/mtime）永远
    // 不会再被算出来，留着只是让 setting.toml 无限长大。path 为空（旧档/手工编辑）
    // 一律保留，宁可留一条也不误删用户刚配好的书。
    std::size_t removed = 0;
    for (auto it = book_overrides.begin(); it != book_overrides.end();) {
        const std::string& path = it->second.book_path;
        if (path.empty()) {
            ++it;
            continue;
        }
        bool alive = true;
        if (exists) {
            alive = exists(path);
        } else {
            std::error_code ec;
            alive = std::filesystem::exists(plat::fs_path_from_utf8(path), ec) && !ec;
            if (ec) alive = true;   // 判不了（权限/网络盘）就当还在，不误删
        }
        if (alive) {
            ++it;
            continue;
        }
        it = book_overrides.erase(it);
        ++removed;
    }
    return removed;
}

// ---- P5.2：统一数据根（单点解析；优先级与消费方见 AppSettings.height 声明处） ----
std::string effective_data_dir(const AppSettings& s, bool* fellBack)
{
    if (fellBack) *fellBack = false;

    // 1) 测试/便携钩子：SR_SETTINGS_DIR 最高优先（沙盒隔离与钩子文件语义不变）
    const std::string env = plat::get_env("SR_SETTINGS_DIR");
    if (!env.empty()) {
        std::string d = env;
        while (!d.empty() && (d.back() == '/' || d.back() == '\\')) d.pop_back();
        return d.empty() ? std::string() : d + "/";
    }

    // 2) 用户自定义 [storage] data_dir：建目录 + 写探测；失败置 fellBack 回退默认
    if (!s.data_dir.empty()) {
        std::string d = s.data_dir;
        while (!d.empty() && (d.back() == '/' || d.back() == '\\')) d.pop_back();
        std::error_code ec;
        std::filesystem::create_directories(plat::fs_path_from_utf8(d), ec);
        const std::string probe = d + "/.write_probe";
        FILE* f = plat::fopen_utf8(probe, "wb");
        if (f) {
            std::fclose(f);
            std::error_code rmc;
            std::filesystem::remove(plat::fs_path_from_utf8(probe), rmc);
        }
        if (!ec && f) {
            if (!d.empty() && d.back() != '/') d += "/";
            return d;
        }
        if (fellBack) *fellBack = true;
    }

    // 3) 默认：与 setting.toml 同目录——配置与数据统一存放
    return plat::config_dir();
}

std::string settings_file_path()
{
    return settings_dir8() + srpaths::kSettingsFileName;
}
