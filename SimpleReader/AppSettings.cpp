#include "AppSettings.h"

// 全局设置持久化：%APPDATA%\SimpleReader\settings.ini
// 轻量 INI（无第三方依赖）；夜色/漫画设置为应用级（不随书存档）。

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

    wchar_t buf[16] = {};
    GetPrivateProfileStringW(L"comic", L"rtl", L"0", buf, 15, ini.c_str());
    comic_rtl = (buf[0] == L'1');
    GetPrivateProfileStringW(L"comic", L"fit_width", L"1", buf, 15, ini.c_str());
    comic_fit_width = (buf[0] != L'0');
}

void AppSettings::save_global() {
    const std::wstring ini = ini_path();

    wchar_t buf[16] = {};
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
}
