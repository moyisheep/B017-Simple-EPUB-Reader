// ============================================================
// SdlFont.cpp —— SDL 后端字体库/注册表/shaping/回退（FreeType+HarfBuzz+fontconfig）
// ============================================================
#include "SdlFont.h"

#include <algorithm>
#include <cstring>
#include <mutex>

#include <fontconfig/fontconfig.h>

#ifdef _WIN32
#include <windows.h>
#endif

#include "../Platform/Platform.h"   // plat::fs_path_from_utf8（UTF-8 路径）

namespace render {
namespace sdl_detail {

// ---- 句柄注册表 ----
namespace {
std::mutex g_font_mtx;
std::unordered_map<litehtml::uint_ptr, std::unique_ptr<SdlFontRec>> g_fonts;
litehtml::uint_ptr g_next_id = 1;
} // namespace

litehtml::uint_ptr register_font(SdlFontRec rec)
{
    std::lock_guard<std::mutex> lk(g_font_mtx);
    const litehtml::uint_ptr id = g_next_id++;
    g_fonts.emplace(id, std::make_unique<SdlFontRec>(std::move(rec)));
    return id;
}

const SdlFontRec* lookup_font(litehtml::uint_ptr h)
{
    std::lock_guard<std::mutex> lk(g_font_mtx);
    auto it = g_fonts.find(h);
    return it == g_fonts.end() ? nullptr : it->second.get();
}

void unregister_font(litehtml::uint_ptr h)
{
    std::lock_guard<std::mutex> lk(g_font_mtx);
    g_fonts.erase(h);
}

// ---- 字体库 ----
FontLibrary::FontLibrary()
{
    FT_Init_FreeType(&ft);
#ifdef _WIN32
    // fontconfig 需配置文件定位系统字体目录。未显式指定 FONTCONFIG_FILE 时，
    // 自动指向 exe 同目录的 fonts.conf（随包部署，指向 C:\Windows\Fonts），免手动 env。
    if (!std::getenv("FONTCONFIG_FILE")) {
        char mod[MAX_PATH] = {0};
        if (GetModuleFileNameA(nullptr, mod, MAX_PATH)) {
            std::string dir(mod);
            const size_t slash = dir.find_last_of("\\/");
            if (slash != std::string::npos) dir.resize(slash);
            const std::string conf = dir + "\\fonts.conf";
            if (GetFileAttributesA(conf.c_str()) != INVALID_FILE_ATTRIBUTES) {
                static std::string env = "FONTCONFIG_FILE=" + conf;
                _putenv(env.c_str());
            }
        }
    }
#endif
}

FontLibrary::~FontLibrary()
{
    for (auto& kv : sys_faces) if (kv.second) FT_Done_Face(kv.second);
    for (auto& pf : private_fonts) if (pf.face) FT_Done_Face(pf.face);
    if (ft) FT_Done_FreeType(ft);
}

FontLibrary& font_library()
{
    static FontLibrary lib;
    return lib;
}

bool FontLibrary::match_system(const std::string& family, bool bold, bool italic,
                               std::string& file, int& face_index)
{
    FcConfig* cfg = FcInitLoadConfigAndFonts();
    if (!cfg) return false;
    FcPattern* pat = FcPatternCreate();
    if (!family.empty()) FcPatternAddString(pat, FC_FAMILY, reinterpret_cast<const FcChar8*>(family.c_str()));
    FcPatternAddInteger(pat, FC_WEIGHT, bold ? FC_WEIGHT_BOLD : FC_WEIGHT_REGULAR);
    FcPatternAddInteger(pat, FC_SLANT, italic ? FC_SLANT_ITALIC : FC_SLANT_ROMAN);
    FcConfigSubstitute(cfg, pat, FcMatchPattern);
    FcDefaultSubstitute(pat);
    FcResult res;
    FcPattern* match = FcFontMatch(cfg, pat, &res);
    FcPatternDestroy(pat);
    bool ok = false;
    if (match) {
        FcChar8* fpath = nullptr;
        int idx = 0;
        if (FcPatternGetString(match, FC_FILE, 0, &fpath) == FcResultMatch && fpath) {
            file = reinterpret_cast<const char*>(fpath);
            FcPatternGetInteger(match, FC_INDEX, 0, &idx);
            face_index = idx;
            ok = true;
        }
        FcPatternDestroy(match);
    }
    FcConfigDestroy(cfg);
    if (std::getenv("SR_BACKEND_TRACE")) {
        std::fprintf(stderr, "[fc] match family='%s' ok=%d file='%s'\n",
                     family.c_str(), ok ? 1 : 0, file.c_str());
        std::fflush(stderr);
    }
    return ok;
}

FT_Face FontLibrary::system_face(const std::string& file, int face_index)
{
    const std::string key = file + "|" + std::to_string(face_index);
    auto it = sys_faces.find(key);
    if (it != sys_faces.end()) return it->second;
    FT_Face face = nullptr;
    if (FT_New_Face(ft, file.c_str(), face_index, &face) != 0) face = nullptr;
    sys_faces.emplace(key, face);
    return face;
}

FT_Face FontLibrary::memory_face(const std::shared_ptr<const std::vector<std::uint8_t>>& bytes)
{
    if (!bytes || bytes->empty()) return nullptr;
    FT_Face face = nullptr;
    if (FT_New_Memory_Face(ft, bytes->data(), static_cast<FT_Long>(bytes->size()), 0, &face) != 0)
        return nullptr;
    return face;
}

FT_Face FontLibrary::covering_face(const SdlFontRec& rec, std::uint32_t cp)
{
    // base / css_chain 覆盖优先
    if (rec.base && FT_Get_Char_Index(rec.base, cp) != 0) return rec.base;
    for (FT_Face f : rec.css_chain)
        if (f && FT_Get_Char_Index(f, cp) != 0) return f;
    // fontconfig 覆盖匹配：按码点找系统字面
    FcConfig* cfg = FcInitLoadConfigAndFonts();
    if (!cfg) return rec.base;
    FcCharSet* cs = FcCharSetCreate();
    FcCharSetAddChar(cs, cp);
    FcPattern* pat = FcPatternCreate();
    FcPatternAddCharSet(pat, FC_CHARSET, cs);
    FcConfigSubstitute(cfg, pat, FcMatchPattern);
    FcDefaultSubstitute(pat);
    FcResult res;
    FcPattern* match = FcFontMatch(cfg, pat, &res);
    FcPatternDestroy(pat);
    FcCharSetDestroy(cs);
    FT_Face found = nullptr;
    if (match) {
        FcChar8* fpath = nullptr; int idx = 0;
        if (FcPatternGetString(match, FC_FILE, 0, &fpath) == FcResultMatch && fpath) {
            FcPatternGetInteger(match, FC_INDEX, 0, &idx);
            found = system_face(reinterpret_cast<const char*>(fpath), idx);
        }
        FcPatternDestroy(match);
    }
    FcConfigDestroy(cfg);
    return found ? found : rec.base;
}

void set_face_size(FT_Face face, float px)
{
    if (!face) return;
    FT_Set_Pixel_Sizes(face, 0, static_cast<FT_UInt>(px + 0.5f));
}

float shape_width(FT_Face face, const char* text, std::size_t n, float px)
{
    if (!face || !text || n == 0) return 0.0f;
    set_face_size(face, px);
    hb_font_t* hb_font = hb_ft_font_create(face, nullptr);
    if (!hb_font) return 0.0f;
    hb_buffer_t* buf = hb_buffer_create();
    hb_buffer_add_utf8(buf, text, static_cast<int>(n), 0, static_cast<int>(n));
    hb_buffer_guess_segment_properties(buf);
    hb_shape(hb_font, buf, nullptr, 0);
    unsigned int len = 0;
    hb_glyph_position_t* pos = hb_buffer_get_glyph_positions(buf, &len);
    float w = 0.0f;
    for (unsigned int i = 0; i < len; ++i)
        w += static_cast<float>(pos[i].x_advance) / 64.0f;
    hb_buffer_destroy(buf);
    hb_font_destroy(hb_font);
    return w;
}

std::vector<FontSegment> plan_segments(const SdlFontRec& rec, const char* text,
                                       std::size_t n)
{
    std::vector<FontSegment> segs;
    FontLibrary& lib = font_library();
    std::size_t i = 0;
    while (i < n) {
        // 解码一个 UTF-8 码点
        std::uint32_t cp = 0; std::size_t adv = 1;
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c < 0x80) { cp = c; adv = 1; }
        else if ((c & 0xE0) == 0xC0 && i + 1 < n) {
            cp = ((c & 0x1Fu) << 6) | (static_cast<unsigned char>(text[i+1]) & 0x3Fu); adv = 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < n) {
            cp = ((c & 0x0Fu) << 12) | ((static_cast<unsigned char>(text[i+1]) & 0x3Fu) << 6) |
                 (static_cast<unsigned char>(text[i+2]) & 0x3Fu); adv = 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < n) {
            cp = ((c & 0x07u) << 18) | ((static_cast<unsigned char>(text[i+1]) & 0x3Fu) << 12) |
                 ((static_cast<unsigned char>(text[i+2]) & 0x3Fu) << 6) |
                 (static_cast<unsigned char>(text[i+3]) & 0x3Fu); adv = 4;
        }
        FT_Face face = lib.covering_face(rec, cp);
        if (!segs.empty() && segs.back().face == face) {
            segs.back().end = i + adv;
        } else {
            segs.push_back(FontSegment{face, i, i + adv});
        }
        i += adv;
    }
    return segs;
}

} // namespace sdl_detail
} // namespace render
