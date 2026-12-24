// FontEnum.cpp —— 系统已装字体族枚举（跨平台：SDL_EnumerateDirectory + FreeType 读族名）。
#include "Platform.h"

#include <SDL3/SDL.h>

#include <ft2build.h>
#include FT_FREETYPE_H

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <set>
#include <string>
#include <vector>

namespace plat {

namespace {

bool has_font_ext(const char* name)
{
    const std::string s(name ? name : "");
    const std::size_t dot = s.find_last_of('.');
    if (dot == std::string::npos) return false;
    std::string ext = s.substr(dot);
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext == ".ttf" || ext == ".ttc" || ext == ".otf" || ext == ".otc";
}

struct WalkCtx {
    FT_Library lib = nullptr;
    std::set<std::string>* out = nullptr;
};

void read_faces(const std::string& path, WalkCtx& ctx)
{
    if (!ctx.lib) return;
    FT_Face probe = nullptr;
    if (FT_New_Face(ctx.lib, path.c_str(), 0, &probe) != 0) return;
    const long n = probe->num_faces > 0 ? probe->num_faces : 1;
    if (probe->family_name) ctx.out->insert(probe->family_name);
    FT_Done_Face(probe);
    for (long i = 1; i < n && i < 64; ++i) {
        FT_Face face = nullptr;
        if (FT_New_Face(ctx.lib, path.c_str(), i, &face) != 0) continue;
        if (face->family_name) ctx.out->insert(face->family_name);
        FT_Done_Face(face);
    }
}

SDL_EnumerationResult SDLCALL on_entry(void* userdata, const char* dirname, const char* fname)
{
    auto* ctx = static_cast<WalkCtx*>(userdata);
    if (!has_font_ext(fname)) return SDL_ENUM_CONTINUE;
    const std::string full = std::string(dirname) + "/" + std::string(fname);
    if (SDL_GetPathInfo(full.c_str(), nullptr)) read_faces(full, *ctx);
    return SDL_ENUM_CONTINUE;
}

std::vector<std::string> font_dirs()
{
    std::vector<std::string> dirs;
#if defined(_WIN32)
    const std::string windir = get_env("WINDIR");
    if (!windir.empty()) dirs.push_back(windir + "\\Fonts");
    const std::string local = get_env("LOCALAPPDATA");
    if (!local.empty()) dirs.push_back(local + "\\Microsoft\\Windows\\Fonts");
#elif defined(__APPLE__)
    dirs.push_back("/System/Library/Fonts");
    dirs.push_back("/Library/Fonts");
    const std::string home = get_env("HOME");
    if (!home.empty()) dirs.push_back(home + "/Library/Fonts");
#else
    dirs.push_back("/usr/share/fonts");
    dirs.push_back("/usr/local/share/fonts");
    const std::string home = get_env("HOME");
    if (!home.empty()) {
        dirs.push_back(home + "/.fonts");
        dirs.push_back(home + "/.local/share/fonts");
    }
#endif
    return dirs;
}

} // namespace

std::vector<std::string> list_font_families()
{
    std::set<std::string> names;
    FT_Library lib = nullptr;
    if (FT_Init_FreeType(&lib) != 0) return {};
    WalkCtx ctx;
    ctx.lib = lib;
    ctx.out = &names;
    for (const std::string& dir : font_dirs()) {
        SDL_EnumerateDirectory(dir.c_str(), on_entry, &ctx);
    }
    FT_Done_FreeType(lib);
    return std::vector<std::string>(names.begin(), names.end());
}

} // namespace plat
