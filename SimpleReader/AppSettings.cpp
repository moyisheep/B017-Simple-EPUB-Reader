#include "AppSettings.h"

// 全局设置持久化：%APPDATA%\SimpleReader\settings.ini
// 轻量 INI（无第三方依赖）；夜色/漫画设置为应用级（不随书存档）。
// C1：排版/外观/开关/窗口位置全量持久化（原仅 6 项）。

#include <string>

namespace {

    std::wstring ini_path() {
        wchar_t appdata[MAX_PATH] = {};
        GetEnvironmentVariableW(L"APPDATA", appdata, MAX_PATH);
        std::wstring dir = std::wstring(appdata) + L"\\SimpleReader";
        CreateDirectoryW(dir.c_str(), nullptr);
        return dir + L"\\settings.ini";
    }

} // anonymous namespace

void AppSettings::load_global() {
    const std::wstring ini = ini_path();

    night_mode = GetPrivateProfileIntW(L"view", L"night_mode", 0, ini.c_str());
    page_mode = GetPrivateProfileIntW(L"view", L"page_mode", 0, ini.c_str());
    ui_lang = GetPrivateProfileIntW(L"view", L"ui_lang", 0, ini.c_str());
    page_preset = GetPrivateProfileIntW(L"view", L"page_preset", 0, ini.c_str());
    if (night_mode) {
        // 夜间默认背景（与 MainWindow::apply_night 保持一致）
        background_color = D2D1::ColorF{ 0.118f, 0.118f, 0.118f, 1.0f };
    }

    wchar_t buf[64] = {};
    GetPrivateProfileStringW(L"comic", L"rtl", L"0", buf, 15, ini.c_str());
    comic_rtl = (buf[0] == L'1');
    GetPrivateProfileStringW(L"comic", L"fit_width", L"1", buf, 15, ini.c_str());
    comic_fit_width = (buf[0] != L'0');

    // ---- C1：全量持久化（开关/排版/外观/窗口位置） ----
    enableCSS                 = GetPrivateProfileIntW(L"view", L"enable_css", 1, ini.c_str()) != 0;
    enableJS                  = GetPrivateProfileIntW(L"view", L"enable_js", 0, ini.c_str()) != 0;
    enableEPUBFonts           = GetPrivateProfileIntW(L"view", L"enable_epub_fonts", 1, ini.c_str()) != 0;
    enableGlobalCSS           = GetPrivateProfileIntW(L"view", L"enable_global_css", 1, ini.c_str()) != 0;
    enableScrollAnimation     = GetPrivateProfileIntW(L"view", L"enable_scroll_animation", 0, ini.c_str()) != 0;
    enableHoverPreview        = GetPrivateProfileIntW(L"view", L"enable_hover_preview", 1, ini.c_str()) != 0;
    enableClickPreview        = GetPrivateProfileIntW(L"view", L"enable_click_preview", 1, ini.c_str()) != 0;
    enableCustomFont          = GetPrivateProfileIntW(L"view", L"enable_custom_font", 0, ini.c_str()) != 0;
    enableFontRealtimePreview = GetPrivateProfileIntW(L"view", L"enable_font_realtime_preview", 1, ini.c_str()) != 0;
    displayTOC                = GetPrivateProfileIntW(L"view", L"display_toc", 1, ini.c_str()) != 0;
    displayStatusBar          = GetPrivateProfileIntW(L"view", L"display_statusbar", 1, ini.c_str()) != 0;
    displayMenuBar            = GetPrivateProfileIntW(L"view", L"display_menubar", 1, ini.c_str()) != 0;
    displayScrollBar          = GetPrivateProfileIntW(L"view", L"display_scrollbar", 1, ini.c_str()) != 0;
    displayToolbar            = GetPrivateProfileIntW(L"view", L"display_toolbar", 1, ini.c_str()) != 0;
    displayFrameRate          = GetPrivateProfileIntW(L"view", L"display_frame_rate", 1, ini.c_str()) != 0;

    font_size      = GetPrivateProfileIntW(L"typography", L"font_size", 16, ini.c_str());
    line_height    = GetPrivateProfileIntW(L"typography", L"line_height_x100", 150, ini.c_str()) / 100.0f;
    document_width = GetPrivateProfileIntW(L"typography", L"document_width", 600, ini.c_str());
    page_w_mm      = GetPrivateProfileIntW(L"typography", L"page_w_mm", 210, ini.c_str());
    page_h_mm      = GetPrivateProfileIntW(L"typography", L"page_h_mm", 297, ini.c_str());
    page_margin_mm = GetPrivateProfileIntW(L"typography", L"page_margin_mm", 20, ini.c_str());
    tooltip_width  = GetPrivateProfileIntW(L"typography", L"tooltip_width", 500, ini.c_str());

    wchar_t fname[128] = {};
    GetPrivateProfileStringW(L"typography", L"font_name", L"Georgia", fname, 127, ini.c_str());
    {
        // 宽字符 INI 值 → UTF-8（与内部 std::string 同域）
        const int need = WideCharToMultiByte(CP_UTF8, 0, fname, -1, nullptr, 0, nullptr, nullptr);
        if (need > 1) {
            std::string out(static_cast<size_t>(need) - 1, '\0');
            WideCharToMultiByte(CP_UTF8, 0, fname, -1, out.data(), need, nullptr, nullptr);
            font_name = out;
        }
    }
    GetPrivateProfileStringW(L"typography", L"background", L"", buf, 63, ini.c_str());
    {
        int r = 0, g = 0, b = 0;
        if (swscanf_s(buf, L"%d,%d,%d", &r, &g, &b) == 3 && night_mode == 0) {
            background_color = D2D1::ColorF{ r / 255.0f, g / 255.0f, b / 255.0f, 1.0f };
        }
    }

    win_x = GetPrivateProfileIntW(L"window", L"x", -1, ini.c_str());
    win_y = GetPrivateProfileIntW(L"window", L"y", -1, ini.c_str());
    win_w = GetPrivateProfileIntW(L"window", L"w", -1, ini.c_str());
    win_h = GetPrivateProfileIntW(L"window", L"h", -1, ini.c_str());
    win_maximized = GetPrivateProfileIntW(L"window", L"maximized", 0, ini.c_str()) != 0;

    autoscroll_px = GetPrivateProfileIntW(L"view", L"autoscroll_px", 0, ini.c_str());
    paragraph_spacing_px  = GetPrivateProfileIntW(L"typography", L"para_spacing_px", 0, ini.c_str());
    first_line_indent_em  = GetPrivateProfileIntW(L"typography", L"indent_em_x100", 0, ini.c_str()) / 100.0f;
    text_align_justify    = GetPrivateProfileIntW(L"typography", L"justify", 0, ini.c_str()) != 0;

    // C2：主题（无记录时按旧 night_mode 迁移：night=1 → dark）
    theme_id = GetPrivateProfileIntW(L"theme", L"theme_id", -1, ini.c_str());
    if (theme_id < 0) theme_id = (night_mode ? 2 : 0);
}

void AppSettings::save_global() {
    const std::wstring ini = ini_path();

    wchar_t buf[64] = {};
    swprintf_s(buf, L"%d", night_mode ? 1 : 0);
    WritePrivateProfileStringW(L"view", L"night_mode", buf, ini.c_str());
    swprintf_s(buf, L"%d", page_mode);
    WritePrivateProfileStringW(L"view", L"page_mode", buf, ini.c_str());
    swprintf_s(buf, L"%d", ui_lang);
    WritePrivateProfileStringW(L"view", L"ui_lang", buf, ini.c_str());
    swprintf_s(buf, L"%d", page_preset);
    WritePrivateProfileStringW(L"view", L"page_preset", buf, ini.c_str());

    swprintf_s(buf, L"%d", comic_rtl ? 1 : 0);
    WritePrivateProfileStringW(L"comic", L"rtl", buf, ini.c_str());
    swprintf_s(buf, L"%d", comic_fit_width ? 1 : 0);
    WritePrivateProfileStringW(L"comic", L"fit_width", buf, ini.c_str());

    // ---- C1：全量持久化 ----
    auto save_bool = [&](const wchar_t* key, bool v) {
        swprintf_s(buf, L"%d", v ? 1 : 0);
        WritePrivateProfileStringW(L"view", key, buf, ini.c_str());
    };
    save_bool(L"enable_css", enableCSS);
    save_bool(L"enable_js", enableJS);
    save_bool(L"enable_epub_fonts", enableEPUBFonts);
    save_bool(L"enable_global_css", enableGlobalCSS);
    save_bool(L"enable_scroll_animation", enableScrollAnimation);
    save_bool(L"enable_hover_preview", enableHoverPreview);
    save_bool(L"enable_click_preview", enableClickPreview);
    save_bool(L"enable_custom_font", enableCustomFont);
    save_bool(L"enable_font_realtime_preview", enableFontRealtimePreview);
    save_bool(L"display_toc", displayTOC);
    save_bool(L"display_statusbar", displayStatusBar);
    save_bool(L"display_menubar", displayMenuBar);
    save_bool(L"display_scrollbar", displayScrollBar);
    save_bool(L"display_toolbar", displayToolbar);
    save_bool(L"display_frame_rate", displayFrameRate);

    auto save_int = [&](const wchar_t* sec, const wchar_t* key, int v) {
        swprintf_s(buf, L"%d", v);
        WritePrivateProfileStringW(sec, key, buf, ini.c_str());
    };
    save_int(L"typography", L"font_size", font_size);
    save_int(L"typography", L"line_height_x100", static_cast<int>(line_height * 100.0f + 0.5f));
    save_int(L"typography", L"document_width", document_width);
    save_int(L"typography", L"page_w_mm", page_w_mm);
    save_int(L"typography", L"page_h_mm", page_h_mm);
    save_int(L"typography", L"page_margin_mm", page_margin_mm);
    save_int(L"typography", L"tooltip_width", tooltip_width);

    {
        const int need = MultiByteToWideChar(CP_UTF8, 0, font_name.c_str(), -1, nullptr, 0);
        if (need > 0) {
            std::wstring w(static_cast<size_t>(need) - 1, L'\0');
            MultiByteToWideChar(CP_UTF8, 0, font_name.c_str(), -1, w.data(), need);
            WritePrivateProfileStringW(L"typography", L"font_name", w.c_str(), ini.c_str());
        }
    }
    swprintf_s(buf, L"%d,%d,%d",
        static_cast<int>(background_color.r * 255.0f + 0.5f),
        static_cast<int>(background_color.g * 255.0f + 0.5f),
        static_cast<int>(background_color.b * 255.0f + 0.5f));
    WritePrivateProfileStringW(L"typography", L"background", buf, ini.c_str());

    // [window]：壳层退出前先写 win_x..win_maximized 字段，再调本函数落盘
    save_int(L"window", L"x", win_x);
    save_int(L"window", L"y", win_y);
    save_int(L"window", L"w", win_w);
    save_int(L"window", L"h", win_h);
    save_int(L"window", L"maximized", win_maximized ? 1 : 0);

    save_int(L"view", L"autoscroll_px", autoscroll_px);
    save_int(L"typography", L"para_spacing_px", paragraph_spacing_px);
    save_int(L"typography", L"indent_em_x100", static_cast<int>(first_line_indent_em * 100.0f + 0.5f));
    save_int(L"typography", L"justify", text_align_justify ? 1 : 0);

    swprintf_s(buf, L"%d", theme_id);
    WritePrivateProfileStringW(L"theme", L"theme_id", buf, ini.c_str());
}
