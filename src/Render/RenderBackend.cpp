// ============================================================
// RenderBackend.cpp —— 后端中性工厂（Skia 已移除，SDL/FreeType 为唯一渲染后端）
// 宿主经 create_metrics()/create_target() 取抽象面，不依赖具体后端类型。
// ============================================================
#include "RenderInterfaces.h"
#include "FontConfig.h"
#include "SdlBackend.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <system_error>

#include "../Platform/Platform.h"

namespace {

std::string xml_escape(const std::string& s)
{
    std::string o;
    o.reserve(s.size());
    for (char c : s) {
        switch (c) {
        case '&': o += "&amp;"; break;
        case '<': o += "&lt;"; break;
        case '>': o += "&gt;"; break;
        case '"': o += "&quot;"; break;
        default: o += c;
        }
    }
    return o;
}

} // namespace

namespace render {

bool backend_is_sdl() { return true; }

std::unique_ptr<IMetrics> create_metrics()
{
    return create_sdl_metrics();
}

std::unique_ptr<IRenderTarget> create_target(int width_px, int height_px)
{
    return create_sdl_target(width_px, height_px);
}

std::string configure_fontconfig(const std::vector<std::string>& dirs,
                                 const std::string& cache_dir)
{
    if (const char* env = std::getenv("FONTCONFIG_FILE"); env && *env) return env;

    std::string xml = "<?xml version=\"1.0\"?>\n"
                      "<!DOCTYPE fontconfig SYSTEM \"urn:fontconfig:fonts.dtd\">\n"
                      "<fontconfig>\n";
    for (const auto& d : dirs) {
        if (!d.empty()) xml += "  <dir>" + xml_escape(d) + "</dir>\n";
    }
    if (!cache_dir.empty()) xml += "  <cachedir>" + xml_escape(cache_dir) + "</cachedir>\n";
    xml += "  <config></config>\n</fontconfig>\n";

    const std::string dir = plat::config_dir();
    std::error_code ec;
    std::filesystem::create_directories(plat::fs_path_from_utf8(dir), ec);
    const std::string path = dir + "fontconfig.conf";
    if (FILE* f = plat::fopen_utf8(path.c_str(), "wb")) {
        std::fwrite(xml.data(), 1, xml.size(), f);
        std::fclose(f);
    }
#ifdef _WIN32
    _putenv_s("FONTCONFIG_FILE", path.c_str());
#else
    setenv("FONTCONFIG_FILE", path.c_str(), 1);
#endif
    return path;
}

} // namespace render
