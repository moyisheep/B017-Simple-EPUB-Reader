#pragma once
// 全项目唯一的配置文件：setting.toml（plat::config_dir() 下）。
// 旧名 settings.toml 只在首次读取时作为迁移源，迁移后改名为 .bak 留档。
// 字体查找目录/缓存目录也在这个文件里（[fonts] 节），不再随 exe 部署独立
// 的 fonts.conf —— 由 Render 层按配置生成 fontconfig XML。

namespace srpaths {

inline constexpr const char* kSettingsFileName = "setting.toml";
inline constexpr const char* kLegacySettingsFileName = "settings.toml";
inline constexpr const char* kLegacySettingsBackupName = "settings.toml.bak";

} // namespace srpaths
