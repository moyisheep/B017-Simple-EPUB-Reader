// SystemAppearance.cpp — F7 系统深浅色只读探测实现（见 SystemAppearance.h）。
#include "system_appearance.h"

#if defined(_WIN32)
#include <windows.h>
#include <winreg.h>
#pragma comment(lib, "advapi32.lib")   // RegGetValueW
#endif

namespace system_appearance {

Mode detect()
{
#if defined(_WIN32)
    DWORD value = 1;
    DWORD cb = sizeof(value);
    // RRF_RT_REG_DWORD 限定类型；仅打开只读键（KEY_READ 由 RegGetValue 内部处理），
    // 本模块不调用任何 RegSetValue*/RegCreateKey*，不写注册表。
    const LSTATUS st = RegGetValueW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme",
        RRF_RT_REG_DWORD,
        nullptr,
        &value,
        &cb);
    if (st == ERROR_SUCCESS && cb == sizeof(DWORD))
        return value != 0 ? Mode::Light : Mode::Dark;
    return Mode::Unknown;
#else
    // Linux/macOS 暂不探测（本批目标为 Windows 深浅色跟随）；调用方回退手动主题。
    return Mode::Unknown;
#endif
}

bool is_dark()
{
    return detect() == Mode::Dark;
}

} // namespace system_appearance
