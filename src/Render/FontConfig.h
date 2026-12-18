#pragma once
// fontconfig 配置（原随 exe 部署的 data/fonts.conf 已折进 setting.toml [fonts] 节）。
// 这里按配置生成 fontconfig XML 并让 fontconfig 指向它：字体查找目录/缓存目录都
// 可在配置里改，不再需要单独维护一个字体配置文件。
#include <string>
#include <vector>

namespace render {

// fontconfig 认识的字面占位符：系统字体目录 / 用户缓存目录。
inline constexpr const char* kDefaultFontDir = "WINDOWSFONTDIR";
inline constexpr const char* kDefaultFontCacheDir = "LOCAL_APPDATA_FONTCONFIG_CACHE";

// 生成配置（plat::config_dir()/fontconfig.conf）并设置 FONTCONFIG_FILE。
// 环境已显式给出 FONTCONFIG_FILE 时直接返回该路径、不覆盖用户选择。
std::string configure_fontconfig(const std::vector<std::string>& dirs,
                                 const std::string& cache_dir);

} // namespace render
