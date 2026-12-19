// ============================================================
// SdlMetrics.cpp —— render::IMetrics 的 FreeType+HarfBuzz+fontconfig 实现
// 语义对齐 SkiaMetrics：私有字体优先 → @font-face 别名 → 系统匹配 → CJK/默认兜底；
// 逐码点字体链回退；度量正号约定一致；宽度缓存键地址无关。
// ============================================================
#include "SdlMetrics.h"
#include "SdlFont.h"

#include FT_TRUETYPE_TABLES_H

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <iterator>
#include <unordered_map>

#include "../Platform/Platform.h"

namespace render {

namespace {
bool icase_eq(const char* a, const char* b)
{
    if (!a || !b) return false;
    while (*a && *b) {
        if (std::tolower(static_cast<unsigned char>(*a)) !=
            std::tolower(static_cast<unsigned char>(*b))) return false;
        ++a; ++b;
    }
    return *a == *b;
}
std::vector<std::string> split_families(const std::string& fam)
{
    std::vector<std::string> out;
    std::string cur;
    bool in_quote = false;
    for (char c : fam) {
        if (c == '"' || c == '\'') { in_quote = !in_quote; continue; }
        if (c == ',' && !in_quote) {
            // trim
            size_t b = cur.find_first_not_of(" \t");
            size_t e = cur.find_last_not_of(" \t");
            if (b != std::string::npos) out.push_back(cur.substr(b, e - b + 1));
            cur.clear();
        } else cur += c;
    }
    size_t b = cur.find_first_not_of(" \t");
    size_t e = cur.find_last_not_of(" \t");
    if (b != std::string::npos) out.push_back(cur.substr(b, e - b + 1));
    return out;
}
bool is_cjk_family(const std::string& fam)
{
    for (unsigned char c : fam) if (c >= 0x80) return true;
    static const char* kw[] = {"cjk", "noto sans sc", "noto serif sc", "song", "hei",
                               "ming", "kai", "simhei", "simsun", "microsoft yahei",
                               "pingfang", "source han"};
    std::string low;
    for (char c : fam) low += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (const char* k : kw) if (low.find(k) != std::string::npos) return true;
    return false;
}
} // namespace

struct SdlMetrics::Impl {
    std::string default_font_name = "sans-serif";
    FontAliasMap alias;
    FontMemoryAliasMap alias_memory;
    FontLocalAliasMap alias_local;
    std::unordered_map<std::string, litehtml::pixel_t> width_cache;
    // 族名解析缓存（含未命中）：key = fam|bold|italic -> FT_Face（可空）
    std::unordered_map<std::string, FT_Face> family_cache;
    // 本书私有字体（@font-face）：每实例一份。换章/换书的 clear 不再触碰进程级表，
    // 多 worker 并发同步不会互相清掉对方字幕 —— 字面本身由 FontLibrary::mem_face_cache
    // 唯一持有（内容哈希复用），这里只借用 FT_Face。
    std::vector<sdl_detail::PrivateFont> private_fonts;
};

SdlMetrics::SdlMetrics() : m_impl(std::make_unique<Impl>()) {}
SdlMetrics::~SdlMetrics() = default;

litehtml::uint_ptr SdlMetrics::create_font(const litehtml::font_description& descr,
                                           litehtml::font_metrics* fm)
{
    if (!fm) return 0;
    const float sz = (static_cast<float>(descr.size) > 0.0f) ? static_cast<float>(descr.size) : 16.0f;
    const bool bold = descr.weight >= 600;
    const bool italic = descr.style != litehtml::font_style_normal;
    sdl_detail::FontLibrary& lib = sdl_detail::font_library();
    // 持锁遍历本实例 private_fonts / 读字面度量，避免与 clear/add 私有字体竞态。
    std::lock_guard<std::recursive_mutex> ftlk(sdl_detail::ft_mutex());

    auto resolve_family = [&](const std::string& fam) -> FT_Face {
        const std::string key = fam + "|" + (bold ? "b" : "n") + "|" + (italic ? "i" : "u");
        auto it = m_impl->family_cache.find(key);
        if (it != m_impl->family_cache.end()) return it->second;
        FT_Face found = nullptr;
        // 数学字面直通：STIXGeneral 族名直接取进程级数学字面（与光栅路径同源）。
        if (icase_eq(fam.c_str(), "STIXGeneral") || icase_eq(fam.c_str(), "STIX General")) {
            found = sdl_detail::math_face(bold, italic);
        }
        // 1) 本书私有字体（族名匹配，实例级表）
        for (auto& pf : m_impl->private_fonts) {
            if (found) break;
            if (icase_eq(pf.family.c_str(), fam.c_str())) { found = pf.face; break; }
        }
        // 2) 内存别名
        if (!found) {
            auto mit = m_impl->alias_memory.find(fam);
            if (mit != m_impl->alias_memory.end()) {
                for (auto& bytes : mit->second) {
                    FT_Face f = lib.memory_face(bytes);
                    if (f) { found = f; break; }
                }
            }
        }
        // 3) 路径别名
        if (!found) {
            auto ait = m_impl->alias.find(fam);
            if (ait != m_impl->alias.end()) {
                for (auto& path : ait->second) {
                    std::ifstream f(plat::fs_path_from_utf8(path.c_str()), std::ios::binary);
                    if (!f) continue;
                    auto bytes = std::make_shared<std::vector<std::uint8_t>>(
                        (std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
                    FT_Face face = lib.memory_face(bytes);
                    if (face) { found = face; break; }
                }
            }
        }
        // 4) local() 列表 + 系统匹配（fontconfig）
        if (!found) {
            std::string file; int idx = 0;
            bool matched = false;
            auto lit = m_impl->alias_local.find(fam);
            if (lit != m_impl->alias_local.end()) {
                for (auto& ln : lit->second) {
                    if (lib.match_system(ln, bold, italic, file, idx)) { matched = true; break; }
                }
            }
            if (!matched) matched = lib.match_system(fam, bold, italic, file, idx);
            if (matched) found = lib.system_face(file, idx);
        }
        m_impl->family_cache.emplace(key, found);
        return found;
    };

    FT_Face base = nullptr;
    std::vector<FT_Face> chain;
    for (const std::string& fam : split_families(descr.family)) {
        FT_Face cand = resolve_family(fam);
        if (!cand) continue;
        if (!base) { base = cand; continue; }
        if (std::find(chain.begin(), chain.end(), cand) == chain.end() && cand != base)
            chain.push_back(cand);
    }
    if (std::getenv("SR_BACKEND_TRACE")) {
        std::fprintf(stderr, "[sdlfont] create family='%s' base=%p\n", descr.family.c_str(), (void*)base);
        std::fflush(stderr);
    }
    // 兜底：CJK / 默认族
    if (!base) {
        std::string file; int idx = 0;
        if (is_cjk_family(descr.family)) {
            for (const char* cjk : {"Noto Sans CJK SC", "Noto Sans CJK",
                                    "WenQuanYi Micro Hei", "Microsoft YaHei"}) {
                if (lib.match_system(cjk, bold, italic, file, idx)) { base = lib.system_face(file, idx); break; }
            }
        }
        if (!base && lib.match_system(m_impl->default_font_name, bold, italic, file, idx))
            base = lib.system_face(file, idx);
        if (!base && lib.match_system("sans-serif", bold, italic, file, idx))
            base = lib.system_face(file, idx);
    }

    sdl_detail::SdlFontRec rec;
    rec.base = base;
    rec.css_chain = std::move(chain);
    rec.size = sz;
    if (base) {
        rec.faux_bold = bold && !(base->style_flags & FT_STYLE_FLAG_BOLD);
        rec.faux_italic = italic && !(base->style_flags & FT_STYLE_FLAG_ITALIC);
    }

    // 度量填充（FT_Size_Metrics，正号约定与 Skia 版一致）
    float ascent = sz * 0.8f, descent = sz * 0.2f, xheight = sz * 0.5f;
    if (base) {
        // 度量必须取自「设好本字号的那个字面」：S3 起 set_face_size 作用在本线程克隆面上，
        // canonical 的 size 不再随调用同步，直接读 base->size 会拿到上一个字号的度量。
        float rawDescent = 0.0f;
        sdl_detail::face_line_metrics(base, sz, &ascent, &rawDescent);
        descent = -rawDescent;
        // FT_Size_Metrics 无 x_height；用 OS/2 表 sxHeight，缺失则按 ascent 近似。
        if (const TT_OS2* os2 = static_cast<const TT_OS2*>(FT_Get_Sfnt_Table(base, FT_SFNT_OS2))) {
            if (os2->sxHeight > 0 && base->units_per_EM > 0)
                xheight = static_cast<float>(os2->sxHeight) * sz / base->units_per_EM;
        }
        if (xheight <= 0.0f) xheight = ascent * 0.5f;
    }
    fm->font_size = litehtml::pixel_t(sz);
    fm->ascent = litehtml::pixel_t(ascent);
    fm->descent = litehtml::pixel_t(descent);
    fm->height = litehtml::pixel_t(ascent + descent);
    if (static_cast<float>(fm->height) <= 0.0f) fm->height = litehtml::pixel_t(sz * 1.2f);
    fm->x_height = litehtml::pixel_t(xheight);
    fm->ch_width = litehtml::pixel_t(sz * 0.6f);
    fm->sub_shift = litehtml::pixel_t(sz / 5.0f);
    fm->super_shift = litehtml::pixel_t(sz / 3.0f);
    fm->draw_spaces = true;
    rec.ascent = ascent;
    rec.descent = descent;
    rec.x_height = xheight;

    rec.decoration_line = descr.decoration_line;
    rec.decoration_style = static_cast<int>(descr.decoration_style);
    rec.decoration_thickness = descr.decoration_thickness.is_predefined()
        ? 0.0f : descr.decoration_thickness.val();
    rec.decoration_color = descr.decoration_color;
    rec.emphasis_style = descr.emphasis_style;
    rec.emphasis_color = descr.emphasis_color;
    rec.emphasis_position = descr.emphasis_position;

    return sdl_detail::register_font(std::move(rec));
}

bool render::query_font_metrics(litehtml::uint_ptr font, FontMetrics& out)
{
    const std::shared_ptr<const sdl_detail::SdlFontRec> rec = sdl_detail::lookup_font(font);
    if (!rec) return false;
    out.size = rec->size;
    out.ascent = rec->ascent;
    out.descent = rec->descent;
    out.x_height = rec->x_height;
    return true;
}

void SdlMetrics::delete_font(litehtml::uint_ptr hFont)
{
    sdl_detail::unregister_font(hFont);
}

litehtml::pixel_t SdlMetrics::text_width(const char* text, litehtml::uint_ptr hFont)
{
    if (!text || !*text || !hFont) return 0;
    const std::shared_ptr<const sdl_detail::SdlFontRec> rec =
        sdl_detail::lookup_font(hFont);
    if (!rec) return 0;
    // 键 = 记录级前缀（base/字号/仿真/回退链，注册时算好）+ 文本。
    // 回退链参与键：同 base/字号但 CSS 族回退顺序不同，逐码点选到的字面不同，
    // 宽度也会不同；遗漏 css_chain 会把两个字体记录的宽度串缓存。
    const std::size_t n = std::strlen(text);
    std::string key;
    key.reserve(rec->cache_prefix.size() + 1 + n);
    key.append(rec->cache_prefix);
    key.push_back('|');
    key.append(text, n);
    auto it = m_impl->width_cache.find(key);
    if (it != m_impl->width_cache.end()) return it->second;

    auto segs = sdl_detail::plan_segments(*rec, text, n);
    float w = 0.0f;
    if (segs.empty()) {
        w = sdl_detail::shape_width(rec->base, text, n, rec->size);
    } else {
        for (auto& seg : segs)
            w += sdl_detail::shape_width(seg.face ? seg.face : rec->base,
                                         text + seg.begin, seg.end - seg.begin, rec->size);
    }
    const litehtml::pixel_t pw = litehtml::pixel_t(w);
    if (m_impl->width_cache.size() > 8192)
        for (int ev = 0; ev < 1024 && !m_impl->width_cache.empty(); ++ev)
            m_impl->width_cache.erase(m_impl->width_cache.begin());
    m_impl->width_cache.emplace(key, pw);
    return pw;
}

litehtml::pixel_t SdlMetrics::text_advance_prefix(const char* text, litehtml::uint_ptr hFont,
                                                  std::size_t byte)
{
    if (!text || byte == 0) return 0;
    const std::size_t n = std::strlen(text);
    if (byte >= n) return text_width(text, hFont);
    while (byte > 0 && (static_cast<unsigned char>(text[byte]) & 0xC0) == 0x80) --byte;
    if (byte == 0) return 0;
    const std::string prefix(text, byte);
    return text_width(prefix.c_str(), hFont);
}

litehtml::pixel_t SdlMetrics::pt_to_px(float pt) const { return pt * 96.0f / 72.0f; }
litehtml::pixel_t SdlMetrics::get_default_font_size() const { return litehtml::pixel_t(16.0f); }
const char* SdlMetrics::get_default_font_name() const { return m_impl->default_font_name.c_str(); }

bool SdlMetrics::add_private_font_memory(const std::uint8_t* data, std::size_t size)
{
    if (!data || size == 0) return false;
    auto bytes = std::make_shared<std::vector<std::uint8_t>>(data, data + size);
    sdl_detail::FontLibrary& lib = sdl_detail::font_library();
    FT_Face face = lib.memory_face(bytes);
    if (!face) return false;
    sdl_detail::PrivateFont pf;
    pf.bytes = bytes;
    pf.face = face;
    pf.family = face->family_name ? face->family_name : "";
    {
        std::lock_guard<std::recursive_mutex> lk(sdl_detail::ft_mutex());
        // 同一字面只登记一次（memory_face 按内容哈希复用字面）：同一本书多份 @font-face
        // 引用同一文件时不堆积等价条目，create_font 的线性族匹配保持有界。
        bool exists = false;
        for (const auto& existing : m_impl->private_fonts)
            if (existing.face == face) { exists = true; break; }
        if (!exists) m_impl->private_fonts.push_back(std::move(pf));
    }
    m_impl->family_cache.clear();
    return true;
}

bool SdlMetrics::add_private_font_file(const char* utf8_path)
{
    if (!utf8_path || !*utf8_path) return false;
    std::ifstream f(plat::fs_path_from_utf8(utf8_path), std::ios::binary);
    if (!f) return false;
    auto bytes = std::make_shared<std::vector<std::uint8_t>>(
        (std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (bytes->empty()) return false;
    return add_private_font_memory(bytes->data(), bytes->size());
}

bool SdlMetrics::build_font_collection() { return true; }

void SdlMetrics::reset_font_cache()
{
    m_impl->width_cache.clear();
    m_impl->family_cache.clear();
}

void SdlMetrics::set_font_alias_map(const FontAliasMap* map)
{
    m_impl->alias = map ? *map : FontAliasMap{};
    m_impl->family_cache.clear();
}
void SdlMetrics::set_font_memory_alias_map(const FontMemoryAliasMap* map)
{
    m_impl->alias_memory = map ? *map : FontMemoryAliasMap{};
    m_impl->family_cache.clear();
}
void SdlMetrics::set_font_local_alias_map(const FontLocalAliasMap* map)
{
    m_impl->alias_local = map ? *map : FontLocalAliasMap{};
    m_impl->family_cache.clear();
}
void SdlMetrics::clear_private_fonts()
{
    // 只清本实例的私有字体表：字面字节与 FT_Face 由 FontLibrary::mem_face_cache 进程级
    // 持有，不受清理影响，因此不存在「退役后仍被既有 SdlFontRec 引用」的悬垂问题，
    // 也不会与其他 worker / UI 线程的字体表互相干扰（旧实现清的是进程级全局表）。
    std::lock_guard<std::recursive_mutex> lk(sdl_detail::ft_mutex());
    m_impl->private_fonts.clear();
    m_impl->family_cache.clear();
}

std::unique_ptr<IMetrics> create_sdl_metrics()
{
    return std::make_unique<SdlMetrics>();
}

} // namespace render
