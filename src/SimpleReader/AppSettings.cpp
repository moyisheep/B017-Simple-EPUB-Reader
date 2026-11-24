#include "AppSettings.h"

// B1：头文件已中立化（不再传递 Windows.h）；本 TU 的旧 INI 迁移 / 宽路径分支
// 为 Windows 专属，按 _WIN32 自引平台头（Linux 独立编译 test_settings_toml 不受影响）。
#ifdef _WIN32
#define NOMINMAX
#include <Windows.h>
#endif

// 全局设置持久化：TOML（toml++ v3.4.0 单头，third_party/tomlpp/toml.hpp）。
// 结构沿用原 INI 的 section/键名（view/comic/typography/window/theme/statusbar），
// 保证 INI→TOML 迁移逐键可核对、用户设置零丢失。
//
// 迁移：启动时若 settings.toml 不存在而 settings.ini 存在（仅 Windows 有旧 INI），
// 用原 GetPrivateProfile* 读取全键 → 写 settings.toml → 旧 ini 改名 settings.ini.bak
// （备份语义，绝不删除）。Linux 无旧 INI 场景，直接 TOML-only。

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

    // SR_SETTINGS_DIR 覆盖默认配置目录（测试/便携部署）；未设置时：
    //   Windows = %APPDATA%\SimpleReader
    //   Linux   = $XDG_CONFIG_HOME/SimpleReader 或 ~/.config/SimpleReader
    fs::path settings_dir()
    {
#ifdef _WIN32
        wchar_t buf[MAX_PATH] = {};
        if (GetEnvironmentVariableW(L"SR_SETTINGS_DIR", buf, MAX_PATH) > 0)
            return fs::path(buf);
        GetEnvironmentVariableW(L"APPDATA", buf, MAX_PATH);
        return fs::path(buf) / L"SimpleReader";
#else
        if (const char* p = std::getenv("SR_SETTINGS_DIR"); p && *p)
            return fs::path(p);
        if (const char* x = std::getenv("XDG_CONFIG_HOME"); x && *x)
            return fs::path(x) / "SimpleReader";
        if (const char* h = std::getenv("HOME"); h && *h)
            return fs::path(h) / ".config" / "SimpleReader";
        return fs::path("SimpleReader");
#endif
    }

    // 宽/窄路径按平台原生形式打开：Windows _wfopen_s（中文路径安全），Linux fopen（UTF-8 字节）
    bool read_file(const fs::path& path, std::string& out)
    {
#ifdef _WIN32
        FILE* f = nullptr;
        if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) return false;
#else
        FILE* f = std::fopen(path.c_str(), "rb");
        if (!f) return false;
#endif
        char buf[4096];
        size_t n = 0;
        while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
        std::fclose(f);
        return true;
    }

    bool write_file(const fs::path& path, const std::string& data)
    {
#ifdef _WIN32
        FILE* f = nullptr;
        if (_wfopen_s(&f, path.c_str(), L"wb") != 0 || !f) return false;
#else
        FILE* f = std::fopen(path.c_str(), "wb");
        if (!f) return false;
#endif
        const bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
        std::fclose(f);
        return ok;
    }

    // [statusbar] 键集：与 Constants.h kStatusItems 的 ini_key 一致（ASCII）
    const char* const kStatusKeys[] = {
        "info", "progress", "current", "time", "font_name", "font_size",
        "line_height", "doc_width", "zoom", "format", "frame_rate", "hover_text" };

    std::wstring to_wide_ascii(const char* s)
    {
        return std::wstring(s, s + std::strlen(s));
    }

    // S-1：宽路径 <-> UTF-8，自包含实现。AppSettings.cpp 同时被
    // test_settings_toml 以单 TU 编译（不链接 platform / wx），故不依赖外部转换库。
    // wchar_t：Windows = UTF-16（含代理对），Linux = UTF-32。
    std::string wide_to_utf8(const std::wstring& ws)
    {
        std::string out;
        for (size_t i = 0; i < ws.size(); ++i)
        {
            uint32_t cp = 0;
            const wchar_t w = ws[i];
            if (sizeof(wchar_t) == 2 && w >= 0xD800 && w <= 0xDBFF && i + 1 < ws.size())
            {
                const wchar_t lo = ws[i + 1];
                if (lo >= 0xDC00 && lo <= 0xDFFF) {
                    cp = 0x10000u + ((uint32_t)(w - 0xD800) << 10) + (uint32_t)(lo - 0xDC00);
                    ++i;
                }
                else cp = (uint32_t)w;
            }
            else cp = (uint32_t)w;

            if (cp <= 0x7F) out += (char)cp;
            else if (cp <= 0x7FF) {
                out += (char)(0xC0 | (cp >> 6));
                out += (char)(0x80 | (cp & 0x3F));
            }
            else if (cp <= 0xFFFF) {
                out += (char)(0xE0 | (cp >> 12));
                out += (char)(0x80 | ((cp >> 6) & 0x3F));
                out += (char)(0x80 | (cp & 0x3F));
            }
            else {
                out += (char)(0xF0 | (cp >> 18));
                out += (char)(0x80 | ((cp >> 12) & 0x3F));
                out += (char)(0x80 | ((cp >> 6) & 0x3F));
                out += (char)(0x80 | (cp & 0x3F));
            }
        }
        return out;
    }

    std::wstring utf8_to_wide(const std::string& s)
    {
        std::wstring out;
        for (size_t i = 0; i < s.size(); )
        {
            const unsigned char c = (unsigned char)s[i];
            uint32_t cp = 0xFFFDu;
            size_t n = 1;
            if (c < 0x80) { cp = c; }
            else if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; n = 2; }
            else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; n = 3; }
            else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; n = 4; }
            if (i + n > s.size()) { cp = 0xFFFDu; n = 1; }
            for (size_t k = 1; k < n; ++k) {
                const unsigned char cc = (unsigned char)s[i + k];
                if ((cc & 0xC0) != 0x80) { cp = 0xFFFDu; break; }
                cp = (cp << 6) | (cc & 0x3F);
            }
            i += n;
            if (sizeof(wchar_t) == 2 && cp > 0xFFFF) {
                const uint32_t v = cp - 0x10000u;
                out += (wchar_t)(0xD800 | (v >> 10));
                out += (wchar_t)(0xDC00 | (v & 0x3FF));
            }
            else out += (wchar_t)cp;
        }
        return out;
    }

    // 原 INI 的 background = "r,g,b" 字符串；夜间模式下沿用深色（与原逻辑一致）
    void apply_background(AppSettings& s, const std::string& bg)
    {
        int r = 0, g = 0, b = 0;
        char c1 = 0, c2 = 0;
        std::istringstream iss(bg);
        if ((iss >> r >> c1 >> g >> c2 >> b) && c1 == ',' && c2 == ',' && s.night_mode == 0)
            s.background_color = Color4F{ r / 255.0f, g / 255.0f, b / 255.0f, 1.0f };
    }

#ifdef _WIN32
    // ---- 迁移期兼容：原 INI 引擎（仅 Windows 编译；Linux 直接 TOML-only） ----

    // 历史版本曾写出重复段（如两个 [view]）。实测 GetPrivateProfile* 读取**最后一个**
    // 同名段，因此迁移读取前把同名段合并为一段：保留最后一段，丢弃它前面的同名段。
    // UTF-8 BOM 一并剥离：profile API 只在 UTF-16 BOM 下按 Unicode 处理，UTF-8 BOM
    // 会被当作数据导致读取异常。
    std::string dedupe_ini_sections(const std::string& text)
    {
        std::string body = text;
        bool hadBom = false;
        if (body.size() >= 3 &&
            static_cast<unsigned char>(body[0]) == 0xEF &&
            static_cast<unsigned char>(body[1]) == 0xBB &&
            static_cast<unsigned char>(body[2]) == 0xBF) {
            hadBom = true;
            body.erase(0, 3);
        }

        struct Block {
            std::string header;
            std::string name;
            std::vector<std::string> lines;
        };
        std::vector<Block> blocks;
        blocks.push_back(Block{});
        std::map<std::string, size_t> seen;
        size_t current = 0;
        bool changed = hadBom;

        std::istringstream in(body);
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();

            const size_t first = line.find_first_not_of(" \t");
            const bool isComment = (first == std::string::npos ||
                                    line[first] == ';' || line[first] == '#');
            const size_t lb = line.find('[');
            const size_t rb = line.find(']');

            if (!isComment && lb == first && rb != std::string::npos && rb > lb) {
                std::string name = line.substr(lb + 1, rb - lb - 1);
                for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                if (seen.count(name)) changed = true;
                Block b;
                b.header = line;
                b.name = name;
                blocks.push_back(std::move(b));
                seen[name] = blocks.size() - 1;
                current = blocks.size() - 1;
                continue;
            }

            blocks[current].lines.push_back(line);
        }

        if (!changed) return text;

        std::string out;
        bool firstLine = true;
        auto emit = [&](const std::string& l) {
            if (!firstLine) out += "\r\n";
            out += l;
            firstLine = false;
        };
        for (size_t i = 0; i < blocks.size(); ++i) {
            if (!blocks[i].name.empty()) {
                bool superseded = false;
                for (size_t j = i + 1; j < blocks.size(); ++j) {
                    if (blocks[j].name == blocks[i].name) { superseded = true; break; }
                }
                if (superseded) continue;
            }
            if (!blocks[i].header.empty()) emit(blocks[i].header);
            for (const auto& l : blocks[i].lines) emit(l);
        }
        out += "\r\n";
        return out;
    }

    void dedupe_ini_file(const fs::path& path)
    {
        FILE* f = nullptr;
        if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) return;
        std::string text;
        {
            char buf[4096];
            size_t n;
            while ((n = fread(buf, 1, sizeof(buf), f)) > 0) text.append(buf, n);
        }
        fclose(f);
        if (text.size() < 4) return;
        // UTF-16 文件由 profile API 正常处理，不做字节级合并（避免损坏编码）
        const unsigned char b0 = static_cast<unsigned char>(text[0]);
        const unsigned char b1 = static_cast<unsigned char>(text[1]);
        if ((b0 == 0xFF && b1 == 0xFE) || (b0 == 0xFE && b1 == 0xFF)) return;

        const std::string fixed = dedupe_ini_sections(text);
        if (fixed == text) return;

        const fs::path tmp = path.wstring() + L".tmp";
        if (_wfopen_s(&f, tmp.c_str(), L"wb") != 0 || !f) return;
        const bool ok = fwrite(fixed.data(), 1, fixed.size(), f) == fixed.size();
        fclose(f);
        if (!ok) { DeleteFileW(tmp.c_str()); return; }
        MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
    }

    // 用原 GetPrivateProfile* 读取全键到 s（键集/默认值与原 ini 引擎完全一致）
    void load_from_ini(AppSettings& s, const fs::path& ini)
    {
        const wchar_t* file = ini.c_str();

        s.night_mode = GetPrivateProfileIntW(L"view", L"night_mode", 0, file);
        s.page_mode = GetPrivateProfileIntW(L"view", L"page_mode", 0, file);
        s.ui_lang = GetPrivateProfileIntW(L"view", L"ui_lang", 0, file);
        s.page_preset = GetPrivateProfileIntW(L"view", L"page_preset", 0, file);
        if (s.night_mode) {
            s.background_color = Color4F{ 0.118f, 0.118f, 0.118f, 1.0f };
        }

        wchar_t buf[64] = {};
        GetPrivateProfileStringW(L"comic", L"rtl", L"0", buf, 15, file);
        s.comic_rtl = (buf[0] == L'1');
        GetPrivateProfileStringW(L"comic", L"fit_width", L"1", buf, 15, file);
        s.comic_fit_width = (buf[0] != L'0');

        s.enableCSS                 = GetPrivateProfileIntW(L"view", L"enable_css", 1, file) != 0;
        s.enableJS                  = GetPrivateProfileIntW(L"view", L"enable_js", 0, file) != 0;
        s.enableEPUBFonts           = GetPrivateProfileIntW(L"view", L"enable_epub_fonts", 1, file) != 0;
        s.enableGlobalCSS           = GetPrivateProfileIntW(L"view", L"enable_global_css", 1, file) != 0;
        s.enableScrollAnimation     = GetPrivateProfileIntW(L"view", L"enable_scroll_animation", 0, file) != 0;
        s.enableHoverPreview        = GetPrivateProfileIntW(L"view", L"enable_hover_preview", 1, file) != 0;
        s.enableClickPreview        = GetPrivateProfileIntW(L"view", L"enable_click_preview", 1, file) != 0;
        s.enableCustomFont          = GetPrivateProfileIntW(L"view", L"enable_custom_font", 0, file) != 0;
        s.enableFontRealtimePreview = GetPrivateProfileIntW(L"view", L"enable_font_realtime_preview", 1, file) != 0;
        s.displayTOC                = GetPrivateProfileIntW(L"view", L"display_toc", 1, file) != 0;
        s.displayStatusBar          = GetPrivateProfileIntW(L"view", L"display_statusbar", 1, file) != 0;
        s.displayMenuBar            = GetPrivateProfileIntW(L"view", L"display_menubar", 1, file) != 0;
        s.displayScrollBar          = GetPrivateProfileIntW(L"view", L"display_scrollbar", 1, file) != 0;
        s.displayToolbar            = GetPrivateProfileIntW(L"view", L"display_toolbar", 1, file) != 0;
        s.displayFrameRate          = GetPrivateProfileIntW(L"view", L"display_frame_rate", 1, file) != 0;

        s.font_size      = GetPrivateProfileIntW(L"typography", L"font_size", 16, file);
        s.line_height    = GetPrivateProfileIntW(L"typography", L"line_height_x100", 150, file) / 100.0f;
        s.document_width = GetPrivateProfileIntW(L"typography", L"document_width", 600, file);
        s.page_w_mm      = GetPrivateProfileIntW(L"typography", L"page_w_mm", 210, file);
        s.page_h_mm      = GetPrivateProfileIntW(L"typography", L"page_h_mm", 297, file);
        s.page_margin_mm = GetPrivateProfileIntW(L"typography", L"page_margin_mm", 20, file);
        s.tooltip_width  = GetPrivateProfileIntW(L"typography", L"tooltip_width", 500, file);

        wchar_t fname[128] = {};
        GetPrivateProfileStringW(L"typography", L"font_name", L"Georgia", fname, 127, file);
        {
            const int need = WideCharToMultiByte(CP_UTF8, 0, fname, -1, nullptr, 0, nullptr, nullptr);
            if (need > 1) {
                std::string out(static_cast<size_t>(need) - 1, '\0');
                WideCharToMultiByte(CP_UTF8, 0, fname, -1, out.data(), need, nullptr, nullptr);
                s.font_name = out;
            }
        }
        GetPrivateProfileStringW(L"typography", L"background", L"", buf, 63, file);
        {
            std::string bg;
            const int need = WideCharToMultiByte(CP_UTF8, 0, buf, -1, nullptr, 0, nullptr, nullptr);
            if (need > 1) {
                bg.resize(static_cast<size_t>(need) - 1, '\0');
                WideCharToMultiByte(CP_UTF8, 0, buf, -1, bg.data(), need, nullptr, nullptr);
            }
            apply_background(s, bg);
        }

        s.win_x = GetPrivateProfileIntW(L"window", L"x", -1, file);
        s.win_y = GetPrivateProfileIntW(L"window", L"y", -1, file);
        s.win_w = GetPrivateProfileIntW(L"window", L"w", -1, file);
        s.win_h = GetPrivateProfileIntW(L"window", L"h", -1, file);
        s.win_maximized = GetPrivateProfileIntW(L"window", L"maximized", 0, file) != 0;

        s.autoscroll_px = GetPrivateProfileIntW(L"view", L"autoscroll_px", 0, file);
        s.paragraph_spacing_px  = GetPrivateProfileIntW(L"typography", L"para_spacing_px", 0, file);
        s.first_line_indent_em  = GetPrivateProfileIntW(L"typography", L"indent_em_x100", 0, file) / 100.0f;
        s.text_align_justify    = GetPrivateProfileIntW(L"typography", L"justify", 0, file) != 0;
        s.body_font_override        = GetPrivateProfileIntW(L"typography", L"body_font_override", 0, file) != 0;
        s.body_font_family_override = GetPrivateProfileIntW(L"typography", L"body_font_family_override", 0, file) != 0;

        s.theme_id = GetPrivateProfileIntW(L"theme", L"theme_id", -1, file);
        if (s.theme_id < 0) s.theme_id = (s.night_mode ? 2 : 0);

        s.statusbar_items.clear();
        for (const char* k : kStatusKeys) {
            const std::wstring wk = to_wide_ascii(k);
            s.statusbar_items[wk] = GetPrivateProfileIntW(L"statusbar", wk.c_str(), 1, file);
        }
    }
#endif // _WIN32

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
            const std::wstring wk = to_wide_ascii(k);
            const auto it = s.statusbar_items.find(wk);
            statusbar.insert_or_assign(k, (it == s.statusbar_items.end() || it->second != 0) ? 1 : 0);
        }
        doc.insert_or_assign("statusbar", std::move(statusbar));

        // S-1 阶段 1：[tabs] = 数组 of table，逐条保存快照会话（宽路径转 UTF-8）
        toml::array tabArray;
        for (const auto& ts : s.tabs)
        {
            toml::table tab;
            tab.insert_or_assign("path", wide_to_utf8(ts.book_path));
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
            s.statusbar_items[to_wide_ascii(k)] = statusbar[k].value_or<int>(1) ? 1 : 0;

        // S-1 阶段 1：[tabs] 数组 of table → TabSession 集合
        s.tabs.clear();
        if (const auto* tabs = doc["tabs"].as_array())
        {
            for (const auto& entry : *tabs)
            {
                if (const auto* t = entry.as_table())
                {
                    TabSession ts;
                    ts.book_path = utf8_to_wide((*t)["path"].value_or(std::string("")));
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
    const fs::path dir = settings_dir();
    std::error_code ec;
    fs::create_directories(dir, ec);
    const fs::path toml_file = dir / "settings.toml";

    toml::table doc;
    bool have_doc = false;
    bool ini_values_kept = false;   // 迁移已读到 ini 但写 toml 失败：保留已读值，不套默认值

    // 1) 首选 TOML
    std::string text;
    if (fs::exists(toml_file) && read_file(toml_file, text)) {
        try {
            doc = toml::parse(text);
            have_doc = true;
        }
        catch (const std::exception&) {
            // 配置损坏：保留字段默认值，不覆盖文件（便于人工修复）
        }
    }

#ifdef _WIN32
    // 2) 迁移：无 TOML 但有旧 INI → 用 profile API 读全键 → 写 TOML → ini 改名 .bak
    if (!have_doc) {
        const fs::path ini_file = dir / "settings.ini";
        if (fs::exists(ini_file)) {
            dedupe_ini_file(ini_file);
            load_from_ini(*this, ini_file);
            ini_values_kept = true;
            doc = build_doc(*this);
            std::ostringstream oss;
            oss << toml::default_formatter(doc);
            if (write_file(toml_file, oss.str())) {
                have_doc = true;
                const fs::path bak_file = dir / "settings.ini.bak";
                MoveFileExW(ini_file.c_str(), bak_file.c_str(), MOVEFILE_REPLACE_EXISTING);
            }
        }
    }
#endif

    // 3) 应用（迁移路径的 doc 即由迁移后的字段重新生成，读回值一致）。
    //    无文件时套空表 → 全默认值（含 statusbar 全 1）；仅当 ini 已读但写盘失败时
    //    保留已读到的旧值，避免这次启动丢失用户设置。
    if (have_doc || !ini_values_kept) apply_doc(*this, doc);
}

void AppSettings::save_global()
{
    const fs::path dir = settings_dir();
    std::error_code ec;
    fs::create_directories(dir, ec);

    const toml::table doc = build_doc(*this);
    std::ostringstream oss;
    oss << toml::default_formatter(doc);
    write_file(dir / "settings.toml", oss.str());
}
