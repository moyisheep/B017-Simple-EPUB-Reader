// SystemAppearance.h — F7：系统深浅色外观只读探测（Windows 注册表；禁止写注册表）。
//
// 仅读取 HKCU\Software\Microsoft\Windows\CurrentVersion\Themes\Personalize
// 下的 AppsUseLightTheme（DWORD：1=浅色，0=深色）。非 Windows 平台或读取失败
// 返回 Unknown，调用方回退到手动预设，绝不假设。
#pragma once

namespace system_appearance {

enum class Mode {
    Unknown = 0,
    Light = 1,
    Dark = 2,
};

// 只读探测当前系统外观。Windows 下走 RegGetValueW（只读键值，不创建/不修改）。
Mode detect();

// 便捷判定：detect() == Dark。
bool is_dark();

} // namespace system_appearance
