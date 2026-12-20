// ============================================================
// SdlFont.cpp —— SDL 后端字体库/注册表/shaping/回退（FreeType+HarfBuzz+fontconfig）
// ============================================================
#include "SdlFont.h"
#include "FontConfig.h"
#include "TextBreak.h"   // is_cjk_latin_boundary：字形对间隙的判据

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <system_error>

#include <fontconfig/fontconfig.h>

#include "../Platform/Platform.h"   // plat::fs_path_from_utf8（UTF-8 路径）
#include "../Platform/MemoryBudget.h"   // 字形缓存向预算申报占用（只申报，不淘汰）

namespace render {
namespace sdl_detail {

// ---- fontconfig 全局缓存 ----
// FcInitLoadConfigAndFonts 会扫描全部系统字体，开销极大；进程级只加载一次。
// 码点→回退字面缓存：同一码点只做一次 fontconfig 覆盖匹配。
namespace {
std::mutex g_fc_mtx;
FcConfig* g_fc_cfg = nullptr;
std::unordered_map<std::uint32_t, FT_Face> g_cp_face_cache;
// 带族名 hint 的覆盖匹配缓存：键 = "族名列表|码点"。与 g_cp_face_cache 分开，
// 同一个码点在不同 font-family 下会命中不同字面（族名 hint 的全部意义）。
std::unordered_map<std::string, FT_Face> g_cov_face_cache;
// FreeType 全局递归锁：字面库（sys_faces/FT_New_Face）与字面操作（set_size/load_glyph）
// 跨线程共享，须串行化。定义于此以便 FontLibrary 方法使用。
std::recursive_mutex g_ft_mtx;
// 克隆面代际号：clear_thread_faces() 递增，各线程池按此丢弃失效条目。
std::atomic<std::uint64_t> g_face_gen{0};
// hb_font 代际号：克隆面被淘汰/释放、hb 缓存被清空时递增；各线程下次 shaping 前
// 销毁自己那份 hb_font（hb_font_t 不跨线程共享，只能各自失效）。
std::atomic<std::uint64_t> g_hb_gen{0};
FcConfig* fc_config()
{
    std::lock_guard<std::mutex> lk(g_fc_mtx);
    if (!g_fc_cfg) g_fc_cfg = FcInitLoadConfigAndFonts();
    return g_fc_cfg;
}
} // namespace

// ---- 句柄注册表 ----
namespace {
// 句柄表是进程级全局；宿主 g_host 也是全局，两者静态析构顺序未定义 —— 若句柄表
// 先析构，随后 TabState 中文档析构调 delete_font 就会在已释放的表上查找
// （~TabState → litehtml::document::~document → unregister_font → 0xC0000005）。
// 用对象析构器在表销毁前先把 alive 置 false，晚到的查找/删除直接变成空操作。
struct FontRegistry {
    std::mutex mtx;
    std::unordered_map<litehtml::uint_ptr, std::shared_ptr<const SdlFontRec>> fonts;
    litehtml::uint_ptr next_id = 1;
    std::atomic<bool> alive{true};
    ~FontRegistry() { alive.store(false, std::memory_order_release); }
};
FontRegistry g_reg;
} // namespace

litehtml::uint_ptr register_font(SdlFontRec rec)
{
    // 宽度缓存键前缀（见 SdlFontRec::cache_prefix）：字面/字号/回退链在这里定型，
    // 之后不再变化，拼一次即可。
    if (rec.cache_prefix.empty()) {
        rec.cache_prefix = std::to_string(reinterpret_cast<std::uintptr_t>(rec.base));
        rec.cache_prefix += '|';
        rec.cache_prefix += std::to_string(static_cast<int>(rec.size * 64.0f + 0.5f));
        rec.cache_prefix += rec.faux_bold ? 'b' : '-';
        rec.cache_prefix += rec.faux_italic ? 'i' : '-';
        // 字距必须进键：只差 letter-spacing 的两条字体记录若共用一个键，
        // 先测量的那条（通常是 0 字距的正文）会把宽度缓存借给后面所有同文本的元素，
        // 表现为「属性生效了但版式一位都没动」。
        rec.cache_prefix += '|';
        rec.cache_prefix += std::to_string(static_cast<int>(rec.letter_spacing * 64.0f + 0.5f));
        // 请求族名也要进键：同一个 base 记录替不同 font-family 复用时（族名只影响逐码点
        // 回退，不影响 base），回退字面可能不同，宽度缓存不能互相借。
        rec.cache_prefix += '|';
        rec.cache_prefix += rec.css_family;
        for (FT_Face f : rec.css_chain) {
            rec.cache_prefix += '|';
            rec.cache_prefix += std::to_string(reinterpret_cast<std::uintptr_t>(f));
        }
    }
    std::lock_guard<std::mutex> lk(g_reg.mtx);
    if (!g_reg.alive.load(std::memory_order_acquire)) return 0;
    const litehtml::uint_ptr id = g_reg.next_id++;
    g_reg.fonts.emplace(id, std::make_shared<const SdlFontRec>(std::move(rec)));
    return id;
}

std::shared_ptr<const SdlFontRec> lookup_font(litehtml::uint_ptr h)
{
    std::lock_guard<std::mutex> lk(g_reg.mtx);
    if (!g_reg.alive.load(std::memory_order_acquire)) return nullptr;
    auto it = g_reg.fonts.find(h);
    return it == g_reg.fonts.end() ? nullptr : it->second;
}

void unregister_font(litehtml::uint_ptr h)
{
    std::lock_guard<std::mutex> lk(g_reg.mtx);
    if (!g_reg.alive.load(std::memory_order_acquire)) return;
    g_reg.fonts.erase(h);
}

// ---- 字体库 ----
FontLibrary::FontLibrary()
{
    FT_Init_FreeType(&ft);
    // fontconfig 需要配置文件才知道去哪找字体：未显式指定 FONTCONFIG_FILE 时按默认
    // 字体目录生成一份（宿主启动时会按 setting.toml [fonts] 更早调用 configure_fontconfig，
    // 此处只兜底测试/无宿主场景）。
    render::configure_fontconfig({ render::kDefaultFontDir }, render::kDefaultFontCacheDir);
}

void FontLibrary::release_all()
{
    std::lock_guard<std::recursive_mutex> lk(g_ft_mtx);
    // hb_font_t 引用 FT_Face：必须先销毁 HarfBuzz 字体，再 FT_Done_Face。
    clear_hb_font_cache();
    // 宽度缓存的是「已算出的像素宽度」，不持有字面；但字面销毁后旧键不再有意义，一并清空。
    clear_width_cache();
    // 字面所有权唯一化：内存字面只由 mem_face_cache 持有，系统字面只由 sys_faces 持有
    // （SdlMetrics 的私有字体表只借用 FT_Face）。逐容器释放会让同一字面被
    // FT_Done_Face 两次——freetype.dll!FT_Done_Face 访问已释放内存，进程退出崩溃
    // （崩溃转储 sr_crash_20261218-121410 / 121603）。
    // 释放顺序：hb 字体（引用 face）→ 线程克隆面 → canonical 面 → 字节。
    for (FT_Face f : thread_faces) if (f) FT_Done_Face(f);
    thread_faces.clear();
    for (auto& kv : sys_faces) if (kv.second) FT_Done_Face(kv.second);
    for (auto& kv : mem_face_cache) if (kv.second) FT_Done_Face(kv.second);
    sys_faces.clear();
    mem_face_cache.clear();
    sources.clear();
    font_data.clear();
    // 释放后再代际失效一次：本函数可能由测试显式调用后又有新绘制，其他线程残留的
    // 池条目/hb 字体必须丢弃（池只丢索引，不会二次 FT_Done_Face）。
    g_face_gen.fetch_add(1, std::memory_order_relaxed);
    g_hb_gen.fetch_add(1, std::memory_order_relaxed);
}

FontLibrary::~FontLibrary()
{
    release_all();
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
    FcConfig* cfg = fc_config();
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
    std::lock_guard<std::recursive_mutex> lk(g_ft_mtx);
    auto it = sys_faces.find(key);
    if (it != sys_faces.end()) return it->second;
    FT_Face face = nullptr;
    if (FT_New_Face(ft, file.c_str(), face_index, &face) != 0) face = nullptr;
    sys_faces.emplace(key, face);
    if (face) {
        FaceSource src;
        src.kind = FaceSource::Kind::system;
        src.file = file;
        src.index = face_index;
        register_source(face, std::move(src));
    }
    return face;
}

FT_Face FontLibrary::memory_face(const std::shared_ptr<const std::vector<std::uint8_t>>& bytes)
{
    if (!bytes || bytes->empty()) return nullptr;
    std::lock_guard<std::recursive_mutex> lk(g_ft_mtx);
    // 内容哈希去重（采样 FNV-1a：尺寸+首尾+跨步样本，字体文件区分度足够且 O(样本)）：
    // 同书字体每章重复登记，命中即复用字面，不再新建/保活，杜绝内存随章数累积。
    const std::size_t n = bytes->size();
    const std::uint8_t* d = bytes->data();
    std::uint64_t h = 1469598103934665603ULL ^ static_cast<std::uint64_t>(n);
    auto mix = [&h](std::uint8_t b) { h ^= b; h *= 1099511628211ULL; };
    const std::size_t edge = n < 1024 ? n : 1024;
    for (std::size_t i = 0; i < edge; ++i) mix(d[i]);
    for (std::size_t i = n - edge; i < n; ++i) mix(d[i]);
    for (std::size_t i = 0; i < n; i += 8192) mix(d[i]);
    auto it = mem_face_cache.find(h);
    if (it != mem_face_cache.end()) return it->second;
    // 保活字节：FT_New_Memory_Face 仅引用数据，不拷贝。
    bool held = false;
    for (const auto& b : font_data) if (b.get() == bytes.get()) { held = true; break; }
    if (!held) font_data.push_back(bytes);
    FT_Face face = nullptr;
    if (FT_New_Memory_Face(ft, bytes->data(), static_cast<FT_Long>(bytes->size()), 0, &face) != 0)
        return nullptr;
    mem_face_cache.emplace(h, face);
    FaceSource src;
    src.kind = FaceSource::Kind::memory;
    src.bytes = bytes;
    register_source(face, std::move(src));
    return face;
}

namespace {

// CSS font-family 列表 → 族名序列（去引号/空白，generic 名原样保留给 fontconfig 展开）。
std::vector<std::string> family_hints(const std::string& css_list)
{
    std::vector<std::string> out;
    std::string current;
    bool in_quote = false;
    const auto push = [&out](const std::string& s) {
        const std::size_t b = s.find_first_not_of(" \t");
        const std::size_t e = s.find_last_not_of(" \t");
        if (b != std::string::npos) out.push_back(s.substr(b, e - b + 1));
    };
    for (char c : css_list) {
        if (c == '"' || c == '\'') { in_quote = !in_quote; continue; }
        if (c == ',' && !in_quote) { push(current); current.clear(); }
        else current += c;
    }
    push(current);
    return out;
}

// generic 关键字 → 具体的 CJK 候选族。本项目生成的 fontconfig 配置只有「字体目录 +
// 缓存目录」，没有 fontconfig 自带那套 serif/sans-serif 别名规则，所以 generic 名在
// FcFontMatch 里等于不存在的族名 —— 不带这一步时 serif 与 sans-serif 会落到同一个
// 汉字字面，设置看起来生效了其实没有。
std::vector<std::string> generic_families(const std::string& css_list)
{
    std::string lower;
    lower.reserve(css_list.size());
    for (char c : css_list) lower += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    // sans-serif 含 "serif"，必须先判无衬线。
    if (lower.find("sans-serif") != std::string::npos || lower.find("monospace") != std::string::npos)
        return {"Microsoft YaHei", "Noto Sans CJK SC", "Source Han Sans SC", "SimHei",
                "WenQuanYi Micro Hei", "PingFang SC"};
    if (lower.find("serif") != std::string::npos)
        return {"SimSun", "NSimSun", "Songti SC", "Noto Serif CJK SC", "Source Han Serif SC",
                "Noto Serif SC", "MingLiU", "STSong"};
    return {};
}

// 有歧义的西文标点：中文书里应跟随汉字字面，英文书里必须留在西文字体。
// 只有邻接判定能分辨两种情况，所以不放进「无歧义全角区」。
bool is_ambiguous_punct(std::uint32_t cp)
{
    return cp == 0x2026 || cp == 0x2014 || cp == 0x2018 || cp == 0x2019 ||
           cp == 0x201C || cp == 0x201D;
}

// 无歧义的全角区（U+3000–303F 含 。「」、U+FF00–FFEF 含 ，；：？！）：
// 正常西文里不会出现，一律跟随汉字字面。
bool is_fullwidth_cp(std::uint32_t cp)
{
    return (cp >= 0x3000 && cp <= 0x303F) || (cp >= 0xFF00 && cp <= 0xFFEF);
}

// 一次 fontconfig 覆盖匹配。families 非空时把族名与（CJK 码点的）lang=zh-cn 作 hint：
// 只给 FC_CHARSET 时 fontconfig 返回「覆盖该字符的系统默认字面」，与请求的族无关，
// 于是汉字恒定落到同一个字面（衬线/无衬线设置对中文失效）。hint 只改变「选哪个覆盖
// 字面」，因此结果必须真的覆盖 cp，否则退回纯 charset 口径 —— 不让修复引入缺字。
FT_Face fc_cover_face(FontLibrary& lib, const std::vector<std::string>& families,
                      std::uint32_t cp, bool cjk)
{
    FcConfig* cfg = fc_config();
    if (!cfg) return nullptr;
    const int passes = families.empty() ? 1 : 2;
    for (int pass = 0; pass < passes; ++pass) {
        const bool use_hint = (pass == 0);
        FcCharSet* cs = FcCharSetCreate();
        FcCharSetAddChar(cs, cp);
        FcPattern* pat = FcPatternCreate();
        FcPatternAddCharSet(pat, FC_CHARSET, cs);
        if (use_hint) {
            for (const std::string& fam : families)
                FcPatternAddString(pat, FC_FAMILY, reinterpret_cast<const FcChar8*>(fam.c_str()));
            if (cjk) FcPatternAddString(pat, FC_LANG, reinterpret_cast<const FcChar8*>("zh-cn"));
        }
        FcConfigSubstitute(cfg, pat, FcMatchPattern);
        FcDefaultSubstitute(pat);
        FcResult res;
        FcPattern* match = FcFontMatch(cfg, pat, &res);
        FcPatternDestroy(pat);
        FcCharSetDestroy(cs);
        FT_Face found = nullptr;
        if (match) {
            FcCharSet* matched = nullptr;
            const bool covers =
                FcPatternGetCharSet(match, FC_CHARSET, 0, &matched) != FcResultMatch || !matched ||
                FcCharSetHasChar(matched, cp) != 0;
            if (covers) {
                FcChar8* fpath = nullptr; int idx = 0;
                if (FcPatternGetString(match, FC_FILE, 0, &fpath) == FcResultMatch && fpath) {
                    FcPatternGetInteger(match, FC_INDEX, 0, &idx);
                    // 只在 g_fc_mtx 之外调 system_face（锁序：fc 先释放，再取 ft）。
                    found = lib.system_face(reinterpret_cast<const char*>(fpath), idx);
                }
            }
            FcPatternDestroy(match);
        }
        if (found || !use_hint) return found;
    }
    return nullptr;
}

} // namespace

FT_Face FontLibrary::covering_face(const SdlFontRec& rec, std::uint32_t cp)
{
    // FT_Face 不是线程安全的：与 set_face_size/加载字形等其他线程共享字面时，
    // 查 charmap 也必须在 g_ft_mtx 下进行。
    {
        std::lock_guard<std::recursive_mutex> lk(g_ft_mtx);
        if (rec.base && FT_Get_Char_Index(rec.base, cp) != 0) return rec.base;
        for (FT_Face f : rec.css_chain)
            if (f && FT_Get_Char_Index(f, cp) != 0) return f;
    }

    // 缓存命中（g_fc_mtx 只保护两张表）。带族名 hint 的匹配结果按「族名列表|码点」分表存，
    // 因为同一码点在不同 font-family 下会命中不同字面。
    std::vector<std::string> families = family_hints(rec.css_family);
    for (const std::string& fam : generic_families(rec.css_family)) families.push_back(fam);
    std::string hint_key;
    if (families.empty()) {
        std::lock_guard<std::mutex> lk(g_fc_mtx);
        auto it = g_cp_face_cache.find(cp);
        if (it != g_cp_face_cache.end()) return it->second ? it->second : rec.base;
    } else {
        hint_key = rec.css_family + '|' + std::to_string(cp);
        std::lock_guard<std::mutex> lk(g_fc_mtx);
        auto it = g_cov_face_cache.find(hint_key);
        if (it != g_cov_face_cache.end()) return it->second ? it->second : rec.base;
    }

    const FT_Face found = fc_cover_face(*this, families, cp, is_cjk_char(cp) != 0);

    {
        std::lock_guard<std::mutex> lk(g_fc_mtx);
        if (families.empty()) {
            g_cp_face_cache.emplace(cp, found);
        } else {
            // 跨书累积上限：超限整表清空（重建代价可接受，胜于无界增长）。
            if (g_cov_face_cache.size() > 4096) g_cov_face_cache.clear();
            g_cov_face_cache.emplace(hint_key, found);
        }
    }
    return found ? found : rec.base;
}

// ---- 字面来源登记 + 线程局部 face 池（字体服务重构 S2）----
namespace {
// 每线程 face 池：canonical FT_Face → 本线程克隆。池本身故意不析构（静态/线程局部
// 析构顺序未定义）；克隆 face 的所有权在 FontLibrary::thread_faces，统一释放。
struct TlFacePool {
    std::unordered_map<FT_Face, FT_Face> clone_of;
    std::unordered_map<FT_Face, std::uint64_t> last_use;
    std::uint64_t tick = 0;
    std::size_t limit = 8;   // 每线程上限：超限按最久未用淘汰并 FT_Done_Face
    // clear_thread_faces() 会释放所有线程的克隆面；线程下次访问时按代际号丢弃旧表，
    // 否则池里残留的是已 FT_Done_Face 的悬垂指针。
    std::uint64_t gen = 0;
};
TlFacePool& tl_pool()
{
    // 普通 thread_local（不是 new 出来的）：析构只清两个容器，不触碰 FT_Library，
    // 因此线程退出时销毁是安全的 —— 克隆面本身的所有权在 FontLibrary::thread_faces。
    static thread_local TlFacePool pool;
    return pool;
}
} // namespace

void FontLibrary::register_source(FT_Face face, FaceSource src)
{
    if (!face) return;
    std::lock_guard<std::recursive_mutex> lk(g_ft_mtx);
    sources[face] = std::move(src);
}

FT_Face FontLibrary::thread_face_locked(FT_Face canonical)
{
    TlFacePool& pool = tl_pool();
    const std::uint64_t gen = g_face_gen.load(std::memory_order_relaxed);
    if (pool.gen != gen) {   // clear_thread_faces() 已释放旧克隆：丢弃本地索引
        pool.clone_of.clear();
        pool.last_use.clear();
        pool.gen = gen;
    }
    if (pool.limit == 0) return canonical;          // 关池：退回共享 canonical
    auto it = pool.clone_of.find(canonical);
    if (it != pool.clone_of.end()) {
        pool.last_use[canonical] = ++pool.tick;
        return it->second;
    }
    auto sit = sources.find(canonical);
    if (sit == sources.end()) return canonical;     // 无来源登记：退回共享 canonical
    const FaceSource& src = sit->second;
    FT_Face clone = nullptr;
    if (src.kind == FaceSource::Kind::system) {
        if (FT_New_Face(ft, src.file.c_str(), src.index, &clone) != 0) clone = nullptr;
    } else if (src.bytes && !src.bytes->empty()) {
        if (FT_New_Memory_Face(ft, src.bytes->data(),
                               static_cast<FT_Long>(src.bytes->size()), 0, &clone) != 0)
            clone = nullptr;
    }
    if (!clone) return canonical;
    // 每线程上限：淘汰最久未用的克隆（本线程独占，淘汰不会影响其他线程在用面）。
    while (pool.clone_of.size() >= pool.limit) {
        FT_Face victim = nullptr;
        std::uint64_t oldest = std::numeric_limits<std::uint64_t>::max();
        for (const auto& kv : pool.clone_of) {
            auto lu = pool.last_use.find(kv.first);
            const std::uint64_t t = (lu == pool.last_use.end()) ? 0 : lu->second;
            if (t <= oldest) { oldest = t; victim = kv.first; }
        }
        if (!victim) break;
        auto vit = pool.clone_of.find(victim);
        if (vit == pool.clone_of.end()) break;
        FT_Face vf = vit->second;
        pool.clone_of.erase(vit);
        pool.last_use.erase(victim);
        auto tit = std::find(thread_faces.begin(), thread_faces.end(), vf);
        if (tit != thread_faces.end()) thread_faces.erase(tit);
        if (vf) FT_Done_Face(vf);
        // 该克隆面可能仍挂在某个线程的 hb_font 里：让所有 hb 缓存下次访问时重建。
        g_hb_gen.fetch_add(1, std::memory_order_relaxed);
    }
    pool.clone_of.emplace(canonical, clone);
    pool.last_use[canonical] = ++pool.tick;
    thread_faces.push_back(clone);
    return clone;
}

FT_Face thread_face(FT_Face canonical)
{
    if (!canonical) return nullptr;
    std::lock_guard<std::recursive_mutex> lk(g_ft_mtx);
    return font_library().thread_face_locked(canonical);
}

void set_thread_face_pool_limit(std::size_t n) { tl_pool().limit = n; }

std::size_t thread_face_pool_size() { return tl_pool().clone_of.size(); }

std::size_t thread_face_total_count()
{
    std::lock_guard<std::recursive_mutex> lk(g_ft_mtx);
    return font_library().thread_faces.size();
}

void clear_thread_faces()
{
    // 只在退出/测试（无并发绘制）时调用：会释放所有线程的克隆面。
    std::lock_guard<std::recursive_mutex> lk(g_ft_mtx);
    FontLibrary& lib = font_library();
    for (FT_Face f : lib.thread_faces) if (f) FT_Done_Face(f);
    lib.thread_faces.clear();
    // 递增代际号：各线程池下次访问自我清空，避免残留已释放的克隆面。
    g_face_gen.fetch_add(1, std::memory_order_relaxed);
    g_hb_gen.fetch_add(1, std::memory_order_relaxed);
}

std::recursive_mutex& ft_mutex() { return g_ft_mtx; }

namespace {
// 字面租约：拿到「本线程可独占使用的等价字面」。克隆面存在时全程无锁；只有字面没有
// 来源可克隆（退回共享 canonical）时才持全局 ft_mutex —— 与旧实现的语义一致。
struct FaceLease {
    FT_Face face = nullptr;
    std::unique_lock<std::recursive_mutex> lock;   // 仅共享 canonical 时持有
    explicit operator bool() const { return face != nullptr; }
};

FaceLease lease_face(FT_Face canonical)
{
    FaceLease lease;
    if (!canonical) return lease;
    // thread_face 内部只短暂持 g_ft_mtx 做池查找/克隆，不覆盖后续 FT 调用。
    FT_Face tf = thread_face(canonical);
    lease.face = tf ? tf : canonical;
    if (lease.face == canonical)
        lease.lock = std::unique_lock<std::recursive_mutex>(g_ft_mtx);
    return lease;
}
} // namespace

// 分数字号：26.6 定点设置，保留 px 的小数部分。
// 整数量化（FT_Set_Pixel_Sizes(px+0.5)）会让「测量按 CSS px、绘制按 CSS px×缩放」
// 两次取整落到不同整数上：125% 缩放下 14px 文字的字形宽比版式盒宽 2.9%，
// 11.5px 窄 6.7%；字号台阶还会互相塌陷（14 与 14.5 画成同一号）。改为分数字号后
// 绘制尺寸恒等于测量尺寸×缩放，误差只剩单字的 hinting 舍入。
bool set_size(FT_Face face, float px)
{
    if (!face || !(px > 0.0f)) return false;
    const long height26 = std::lround(static_cast<double>(px) * 64.0);
    return FT_Set_Char_Size(face, 0, height26, 72, 72) == 0;
}

void set_face_size(FT_Face face, float px)
{
    FaceLease lease = lease_face(face);
    if (!lease) return;
    set_size(lease.face, px);
}

FT_UInt char_index(FT_Face face, std::uint32_t cp)
{
    FaceLease lease = lease_face(face);
    if (!lease) return 0;
    return FT_Get_Char_Index(lease.face, static_cast<FT_ULong>(cp));
}

bool face_line_metrics(FT_Face face, float px, float* ascender, float* descender)
{
    FaceLease lease = lease_face(face);
    if (!lease) return false;
    if (!set_size(lease.face, px)) return false;
    if (!lease.face->size) return false;
    if (ascender) *ascender = static_cast<float>(lease.face->size->metrics.ascender) / 64.0f;
    if (descender) *descender = static_cast<float>(lease.face->size->metrics.descender) / 64.0f;
    return true;
}

bool glyph_ink_metrics(FT_Face face, FT_UInt glyph, float px, float* height, float* bearing_y)
{
    FaceLease lease = lease_face(face);
    if (!lease) return false;
    if (!set_size(lease.face, px)) return false;
    if (FT_Load_Glyph(lease.face, glyph, FT_LOAD_DEFAULT) != 0) return false;
    if (height) *height = static_cast<float>(lease.face->glyph->metrics.height) / 64.0f;
    if (bearing_y) *bearing_y = static_cast<float>(lease.face->glyph->metrics.horiBearingY) / 64.0f;
    return true;
}

namespace {
// hb_font_t 按 (字面, 字号) 缓存：每次 shape 都 hb_ft_font_create/destroy（含一次
// FreeType 尺寸同步）在预排版/测量热路径上占比可观；同一字面的 hb_font 可跨调用复用。
// 注意：hb-ft 的 scale 在创建时取自 face 当前尺寸，字面会被不同字号复用，因此取出后
// 统一 hb_ft_font_changed() 刷新一次。
// 缓存是线程局部的：hb_font_t 内含可变状态，跨线程共享必须整体加锁，而线程字面的
// 前提就是不共享。键因此用「本线程克隆面」的地址（每线程唯一、生命周期由
// FontLibrary::thread_faces 管），不需要再引入 FaceSourceId —— 那会把不同线程的
// hb_font 混进同一格，正是要避免的共享。
struct HbFontKey {
    FT_Face face; int size_q;
    bool operator==(const HbFontKey& o) const { return face == o.face && size_q == o.size_q; }
};
struct HbFontKeyHash {
    std::size_t operator()(const HbFontKey& k) const {
        return std::hash<const void*>()(k.face) ^ (std::hash<int>()(k.size_q) << 3);
    }
};
struct TlHbFontCache {
    std::unordered_map<HbFontKey, hb_font_t*, HbFontKeyHash> map;
    std::uint64_t gen = 0;
};
// 故意堆分配且不析构：线程局部析构顺序与 FontLibrary 未定义，进程退出统一交给内核；
// 与 FontRegistry 同为进程级缓存。
TlHbFontCache& tl_hb_fonts()
{
    static thread_local TlHbFontCache* c = new TlHbFontCache();
    return *c;
}

// 代际号变了（克隆面被淘汰/释放、缓存被显式清空）就销毁本线程的 hb_font 重建。
void refresh_tl_hb_fonts(TlHbFontCache& c)
{
    const std::uint64_t gen = g_hb_gen.load(std::memory_order_relaxed);
    if (c.gen == gen) return;
    for (auto& kv : c.map) if (kv.second) hb_font_destroy(kv.second);
    c.map.clear();
    c.gen = gen;
}

hb_font_t* hb_font_for(FT_Face face, int size_q)
{
    TlHbFontCache& c = tl_hb_fonts();
    refresh_tl_hb_fonts(c);
    const HbFontKey key{face, size_q};
    auto it = c.map.find(key);
    if (it != c.map.end()) {
        hb_ft_font_changed(it->second);   // 字面尺寸可能已被其他字号改动
        return it->second;
    }
    hb_font_t* f = hb_ft_font_create(face, nullptr);
    if (f) c.map.emplace(key, f);
    return f;
}

// hb_buffer_t 线程局部复用：hb_shape 不保留 buffer 内容，clear_contents 后可重复使用。
hb_buffer_t* tl_hb_buffer()
{
    thread_local hb_buffer_t* buf = hb_buffer_create();
    return buf;
}
} // namespace

void clear_hb_font_cache()
{
    // 本线程立即释放，其他线程靠代际号在下次 shaping 前自行释放（hb_font 线程私有）。
    TlHbFontCache& c = tl_hb_fonts();
    for (auto& kv : c.map) if (kv.second) hb_font_destroy(kv.second);
    c.map.clear();
    c.gen = g_hb_gen.fetch_add(1, std::memory_order_relaxed) + 1;
}

namespace {
struct LinearAdvanceKey {
    FT_Face face;
    FT_UInt glyph;
    int size_q;   // css_px × 64
    bool operator==(const LinearAdvanceKey& o) const {
        return face == o.face && glyph == o.glyph && size_q == o.size_q;
    }
};
struct LinearAdvanceHash {
    std::size_t operator()(const LinearAdvanceKey& k) const {
        return std::hash<const void*>()(k.face) ^ (std::hash<FT_UInt>()(k.glyph) << 1) ^
               (std::hash<int>()(k.size_q) << 2);
    }
};
} // namespace

float linear_advance_css(FT_Face canonical, FT_UInt glyph, float css_px)
{
    if (!canonical || !(css_px > 0.0f)) return 0.0f;
    static std::mutex mtx;
    static std::unordered_map<LinearAdvanceKey, float, LinearAdvanceHash> cache;
    const LinearAdvanceKey key{canonical, glyph, static_cast<int>(css_px * 64.0f + 0.5f)};
    {
        std::lock_guard<std::mutex> lk(mtx);
        const auto it = cache.find(key);
        if (it != cache.end()) return it->second;
    }
    FT_Face face = thread_face(canonical);
    if (!face) face = canonical;
    FT_Set_Pixel_Sizes(face, 0, static_cast<FT_UInt>(css_px + 0.5f));
    FT_Fixed advance = 0;
    const float value = FT_Get_Advance(face, glyph, FT_LOAD_NO_HINTING, &advance) == 0
        ? static_cast<float>(advance) / 65536.0f : 0.0f;
    std::lock_guard<std::mutex> lk(mtx);
    if (cache.size() > 65536) cache.clear();   // 防御：极端多字体/多字号场景不无界增长
    cache.emplace(key, value);
    return value;
}

float glyph_step_css(FT_Face face, FT_UInt glyph, float css_px, float letter_spacing_css,
                     std::uint32_t prev_cp, std::uint32_t cp, float pair_gap_css)
{
    float step = linear_advance_css(face, glyph, css_px);   // 基础 advance
    // 字距按 CSS 语义算在「每个字符自己的推进量」里（含行内最后一个字符），
    // 而不是算在相邻字形之间的缝上：版式按词（el_text / el_space）分段测量，
    // 若只在「有前一个字」时才加，每个分段的首字符都会漏一次，行末按段数系统性偏短。
    step += letter_spacing_css;
    if (prev_cp != 0 && pair_gap_css > 0.0f && is_cjk_latin_boundary(prev_cp, cp))
        step += pair_gap_css;                               // 中西文间隙（条件性加）
    return step;
}

float shape_width(FT_Face face, const char* text, std::size_t n, float px)
{
    if (!face || !text || n == 0) return 0.0f;
    // HarfBuzz 的 FT 后端会直接调用 FreeType 加载/度量 face；这里用本线程克隆面，
    // 因此不需要全局锁（旧实现在此处把整套 shaping 串行化）。
    FaceLease lease = lease_face(face);
    if (!lease) return 0.0f;
    set_size(lease.face, px);
    hb_font_t* hb_font = hb_font_for(lease.face, static_cast<int>(px * 64.0f + 0.5f));
    if (!hb_font) return 0.0f;
    hb_buffer_t* buf = tl_hb_buffer();
    if (!buf) return 0.0f;
    hb_buffer_clear_contents(buf);
    hb_buffer_add_utf8(buf, text, static_cast<int>(n), 0, static_cast<int>(n));
    hb_buffer_guess_segment_properties(buf);
    hb_shape(hb_font, buf, nullptr, 0);
    unsigned int len = 0;
    hb_glyph_position_t* pos = hb_buffer_get_glyph_positions(buf, &len);
    float w = 0.0f;
    for (unsigned int i = 0; i < len; ++i)
        w += static_cast<float>(pos[i].x_advance) / 64.0f;
    hb_buffer_clear_contents(buf);
    return w;
}

// ---- 字形位图缓存 ----
namespace {
struct GlyphKey {
    FT_Face face; FT_UInt glyph; int size_q;   // size_q = px*64 量化
    bool operator==(const GlyphKey& o) const {
        return face == o.face && glyph == o.glyph && size_q == o.size_q;
    }
};
struct GlyphKeyHash {
    size_t operator()(const GlyphKey& k) const {
        return std::hash<const void*>()(k.face) ^ (std::hash<FT_UInt>()(k.glyph) << 1) ^
               (std::hash<int>()(k.size_q) << 2);
    }
};

// 命中/未命中累计（多处线程都会走到，用原子累加；取走即清零）。
std::atomic<long long> g_glyph_lookups{0};
std::atomic<long long> g_glyph_misses{0};
// 字形位图字节数：只用于向统一内存预算**申报**占用（见 GlyphBudgetBridge）。
std::atomic<std::size_t> g_glyph_bytes{0};
// 字形缓存只增不删：get_glyph 返回指向缓存元素的裸指针供调用方在锁外读取位图；
// 淘汰（erase）会使已返回的指针悬垂（UAF），且旧版 LRU list 查找为 O(n)。
// 字形集合有限（单书数千），稳定缓存的内存增长可接受；若需限额，必须改为
// shared_ptr 返回值或稳定块分配器后再实现 O(1) LRU。
struct GlyphCache {
    std::unordered_map<GlyphKey, CachedGlyph, GlyphKeyHash> map;
    std::mutex mtx;

    const CachedGlyph* get_or_create_locked(const GlyphKey& key, FT_Face face,
                                            FT_UInt glyph, float px) {
        // 只保护本表；FT 加载用的是调用方传入的「本线程字面」，与锁无关。
        // 锁序约定：退化共享 canonical 时调用方先持 g_ft_mtx，再进本表（ft → glyph）。
        std::lock_guard<std::mutex> lk(mtx);
        auto it = map.find(key);
        if (it != map.end()) {
            g_glyph_lookups.fetch_add(1, std::memory_order_relaxed);
            return &it->second;
        }
        g_glyph_lookups.fetch_add(1, std::memory_order_relaxed);
        g_glyph_misses.fetch_add(1, std::memory_order_relaxed);
        CachedGlyph cg;
        set_size(face, px);
        FT_Error gerr = FT_Load_Glyph(face, glyph, FT_LOAD_RENDER | FT_LOAD_NO_BITMAP);
        if (gerr != 0) gerr = FT_Load_Glyph(face, glyph, FT_LOAD_RENDER);
        if (gerr == 0) {
            FT_GlyphSlot g = face->glyph;
            cg.width = g->bitmap.width;
            cg.rows = g->bitmap.rows;
            cg.bitmap_left = g->bitmap_left;
            cg.bitmap_top = g->bitmap_top;
            cg.advance_x = static_cast<float>(g->advance.x) / 64.0f;
            if (g->bitmap.buffer && cg.rows > 0 && cg.width > 0) {
                cg.pitch = cg.width;
                cg.bitmap.resize(static_cast<size_t>(cg.rows) * cg.width);
                if (g->bitmap.pixel_mode == FT_PIXEL_MODE_MONO) {
                    for (int r = 0; r < cg.rows; ++r) {
                        const std::uint8_t* src = g->bitmap.buffer + static_cast<size_t>(r) * g->bitmap.pitch;
                        std::uint8_t* dst = cg.bitmap.data() + static_cast<size_t>(r) * cg.width;
                        for (int c = 0; c < cg.width; ++c)
                            dst[c] = (src[c >> 3] & (0x80 >> (c & 7))) ? 255 : 0;
                    }
                } else {
                    for (int r = 0; r < cg.rows; ++r)
                        std::memcpy(cg.bitmap.data() + static_cast<size_t>(r) * cg.width,
                                    g->bitmap.buffer + static_cast<size_t>(r) * g->bitmap.pitch, cg.width);
                }
            }
            cg.valid = true;
        }
        auto res = map.emplace(key, std::move(cg));
        if (res.second) {
            g_glyph_bytes.fetch_add(res.first->second.bitmap.size() + sizeof(CachedGlyph) + 64,
                                    std::memory_order_relaxed);
        }
        return &res.first->second;
    }
};

// 字形缓存向统一内存预算**申报占用**，但不参与淘汰 —— 这是有意的账上缺口，
// 必须在 SR_MEM_TRACE 里可见，否则等于在预算表上挖洞还不记账：
//   * get_glyph 把指向缓存元素的裸指针交给调用方在锁外读取，任何 erase 都会让
//     已发出的指针悬垂（UAF），所以本缓存"只增不删"（见上方 GlyphCache 注释）；
//   * 因此它在长会话里是**可观测但不受控**的增长：统计行给出真实字节数，
//     预算不会（也不能）通过淘汰它来回收内存。
// 若要真正限额，先把它改成 shared_ptr 返回值或稳定块分配器，再回来接 cache_trim。
class GlyphBudgetBridge final : public mem::BudgetClient {
public:
    GlyphBudgetBridge() { mem::MemoryBudget::instance().add_client(this); }
    ~GlyphBudgetBridge() override { mem::MemoryBudget::instance().remove_client(this); }
    const char* cache_name() const override { return "sdl-glyph"; }
    std::size_t cache_bytes() const override {
        return g_glyph_bytes.load(std::memory_order_relaxed);
    }
    std::size_t cache_cap() const override { return 0; }     // 0 = 无上限（有意）
    std::size_t cache_floor() const override { return 0; }   // 无保障额：它不需要保护
    std::uint64_t cache_last_use() const override { return 0; }
    std::size_t cache_trim(std::size_t) override { return 0; }   // 不可淘汰（UAF）
    mem::CacheSnapshot cache_stats() const override {
        mem::CacheSnapshot s;
        s.name = cache_name();
        s.bytes = cache_bytes();
        s.cap = 0;
        s.floor = 0;
        const std::uint64_t lookups =
            static_cast<std::uint64_t>(g_glyph_lookups.load(std::memory_order_relaxed));
        const std::uint64_t misses =
            static_cast<std::uint64_t>(g_glyph_misses.load(std::memory_order_relaxed));
        s.hits = lookups > misses ? lookups - misses : 0;
        s.misses = misses;
        s.evicts = 0;
        return s;
    }
};

GlyphBudgetBridge& glyph_budget() {
    static GlyphBudgetBridge bridge;   // 首次调用即注册
    return bridge;
}

GlyphCache& glyph_cache() {
    static GlyphCache cache;
    (void)glyph_budget();   // 首次取字形缓存时把字形占用登记到预算
    return cache;
}

} // namespace

GlyphCacheStats take_glyph_cache_stats()
{
    GlyphCacheStats s;
    s.lookups = g_glyph_lookups.exchange(0, std::memory_order_relaxed);
    s.misses = g_glyph_misses.exchange(0, std::memory_order_relaxed);
    return s;
}

const CachedGlyph* get_glyph(FT_Face face, FT_UInt glyph, float px)
{
    if (!face) return nullptr;
    // 键用 canonical 字面：栅格结果与线程无关，位图全局只存一份（不随线程数翻倍）。
    // 真正做 FT_Load_Glyph 的是本线程克隆面，因此锁内不再有跨线程争用。
    const GlyphKey key{face, glyph, static_cast<int>(px * 64.0f + 0.5f)};
    FaceLease lease = lease_face(face);
    if (!lease) return nullptr;
    // 锁序仍为 ft → glyph（租约退化为共享 canonical 时持 ft 锁，再进 glyph 缓存）。
    return glyph_cache().get_or_create_locked(key, lease.face, glyph, px);
}


// ---- 数学字面（STIX General）----
namespace {
struct MathFontSet {
    FT_Face tf[2][2] = {{nullptr}};
    std::vector<std::shared_ptr<std::vector<std::uint8_t>>> keep;
    bool loaded = false, tried = false;
};
MathFontSet& math_font_set()
{
    static MathFontSet s;
    static std::once_flag once;
    // 懒加载必须一次性且线程安全：公式排版可能同时由预排版 worker 与 UI 线程触发，
    // 未加保护的 s.tried 检查会让两个线程同时 FT_New_Memory_Face 并写 s.keep/tf
    // （重复加载 + 数据竞争，极端情况下字面被覆盖后仍被使用）。
    std::call_once(once, [] {
        FontLibrary& lib = font_library();
        const char* files[2][2] = {
            { "STIXGeneral-Regular.otf", "STIXGeneral-Italic.otf" },
            { "STIXGeneral-Bold.otf", "STIXGeneral-BoldItalic.otf" },
        };
        const std::string dir = plat::exe_dir() + "fonts/";
        bool any = false;
        std::lock_guard<std::recursive_mutex> lk(g_ft_mtx);
        for (int b = 0; b < 2; ++b) {
            for (int i = 0; i < 2; ++i) {
                std::ifstream f(dir + files[b][i], std::ios::binary);
                if (!f) continue;
                auto bytes = std::make_shared<std::vector<std::uint8_t>>(
                    (std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
                if (bytes->empty()) continue;
                FT_Face face = nullptr;
                if (FT_New_Memory_Face(lib.ft, bytes->data(),
                                       static_cast<FT_Long>(bytes->size()), 0, &face) != 0) continue;
                s.tf[b][i] = face;
                s.keep.push_back(bytes);
                FaceSource msrc;
                msrc.kind = FaceSource::Kind::memory;
                msrc.bytes = bytes;
                lib.register_source(face, std::move(msrc));
                any = true;
            }
        }
        s.loaded = any;
        s.tried = true;
    });
    return s;
}
} // namespace

bool math_font_available() { return math_font_set().loaded; }

FT_Face math_face(bool bold, bool italic)
{
    MathFontSet& s = math_font_set();
    const int b = bold ? 1 : 0, i = italic ? 1 : 0;
    if (s.tf[b][i]) return s.tf[b][i];
    if (s.tf[0][0]) return s.tf[0][0];
    return nullptr;
}

FT_Face fallback_face_cp(std::uint32_t cp)
{
    {
        std::lock_guard<std::mutex> lk(g_fc_mtx);
        auto it = g_cp_face_cache.find(cp);
        if (it != g_cp_face_cache.end()) return it->second;
    }
    FcConfig* cfg = fc_config();
    if (!cfg) return nullptr;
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
            found = font_library().system_face(reinterpret_cast<const char*>(fpath), idx);
        }
        FcPatternDestroy(match);
    }
    std::lock_guard<std::mutex> lk(g_fc_mtx);
    g_cp_face_cache.emplace(cp, found);
    return found;
}

std::vector<FontSegment> plan_segments(const SdlFontRec& rec, const char* text,
                                       std::size_t n)
{
    std::vector<FontSegment> segs;
    if (!text || n == 0) return segs;
    FontLibrary& lib = font_library();

    // 先整段解码：中文标点是否跟随汉字取决于**邻接**码点，逐码点原地决定看不到后一个字符。
    struct Decoded { std::size_t begin; std::size_t end; std::uint32_t cp; };
    std::vector<Decoded> cps;
    cps.reserve(n);
    for (std::size_t i = 0; i < n; ) {
        std::uint32_t cp = 0;
        const std::size_t adv = utf8_next_cp(text, n, i, &cp);
        cps.push_back(Decoded{i, i + adv, cp});
        i += adv;
    }

    // 汉字字面：首次需要时解析一次（覆盖 U+4E2D 的字面就是本段正文的汉字字面）。
    FT_Face han_face = nullptr;
    bool han_resolved = false;
    const auto han_face_of = [&]() {
        if (!han_resolved) { han_face = lib.covering_face(rec, 0x4E2D); han_resolved = true; }
        return han_face;
    };

    for (std::size_t k = 0; k < cps.size(); ++k) {
        const std::uint32_t cp = cps[k].cp;
        FT_Face face = nullptr;
        if (is_fullwidth_cp(cp)) {
            // 无歧义全角区：正常西文里不出现，直接跟随汉字字面。
            face = han_face_of();
        } else if (is_ambiguous_punct(cp)) {
            // … — “ ” ‘ ’：任一侧是 CJK 才跟随汉字；英文书里保持西文字形。
            const std::uint32_t prev = (k > 0) ? cps[k - 1].cp : 0;
            const std::uint32_t next = (k + 1 < cps.size()) ? cps[k + 1].cp : 0;
            if (is_cjk_char(prev) || is_cjk_char(next)) face = han_face_of();
        }
        // 汉字字面缺该字形时退回常规回退（绝不为了统一字面把标点画成空白）。
        if (face && face != rec.base && char_index(face, cp) == 0) face = nullptr;
        if (!face) face = lib.covering_face(rec, cp);
        if (!segs.empty() && segs.back().face == face) {
            segs.back().end = cps[k].end;
        } else {
            segs.push_back(FontSegment{face, cps[k].begin, cps[k].end});
        }
    }
    return segs;
}

} // namespace sdl_detail
} // namespace render

// ============================================================
// 宽度原语 SdlFontRec::advance_css —— 测量与绘制的唯一口径
// ============================================================
namespace render {
namespace sdl_detail {
namespace {

// 逐码点 advance 求和（CSS px，不取整）。与 SdlBackend::draw_text 完全同源：
// 同一条 UTF-8 解码 + char_index + linear_advance_css。
// prev_cp 由调用方跨段携带：分段只影响字面选择，不影响「每两个相邻码点之间加一次字距」。
// 若每段各自从 0 起步，段首字形会漏掉一次字距，测量随分段数偏小（绘制侧一直是跨段延续的）。
float advance_sum_css(FT_Face face, const char* text, std::size_t n, float px,
                      float letter_spacing, std::uint32_t& prev_cp)
{
    if (!face || !text || n == 0 || px <= 0.0f) return 0.0f;
    set_face_size(face, px);
    float total = 0.0f;
    std::size_t i = 0;
    while (i < n) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        std::uint32_t cp = c;
        std::size_t adv = 1;
        if (c >= 0x80) {
            if ((c & 0xE0) == 0xC0 && i + 1 < n) {
                cp = ((c & 0x1Fu) << 6) | (static_cast<unsigned char>(text[i + 1]) & 0x3Fu);
                adv = 2;
            } else if ((c & 0xF0) == 0xE0 && i + 2 < n) {
                cp = ((c & 0x0Fu) << 12) | ((static_cast<unsigned char>(text[i + 1]) & 0x3Fu) << 6) |
                     (static_cast<unsigned char>(text[i + 2]) & 0x3Fu);
                adv = 3;
            } else if ((c & 0xF8) == 0xF0 && i + 3 < n) {
                cp = ((c & 0x07u) << 18) | ((static_cast<unsigned char>(text[i + 1]) & 0x3Fu) << 12) |
                     ((static_cast<unsigned char>(text[i + 2]) & 0x3Fu) << 6) |
                     (static_cast<unsigned char>(text[i + 3]) & 0x3Fu);
                adv = 4;
            }
        }
        total += glyph_step_css(face, char_index(face, cp), px, letter_spacing, prev_cp, cp, 0.0f);
        prev_cp = cp;
        i += adv;
    }
    return total;
}

// 原语自带缓存：键含字体记录标识（cache_prefix 已含 base/字号/仿真/回退链身份）+ 文本。
// 调用点不再各自缓存，避免「同一文本两套口径两份缓存」的历史问题。
struct WidthCache {
    std::unordered_map<std::string, float> map;
    std::mutex mtx;
    const float* find(const std::string& k)
    {
        std::lock_guard<std::mutex> lk(mtx);
        auto it = map.find(k);
        return it == map.end() ? nullptr : &it->second;
    }
    void put(const std::string& k, float v)
    {
        std::lock_guard<std::mutex> lk(mtx);
        // 分片淘汰：整表 clear 会让下一帧全部重算（ellipsize 逐字测量时是明显尖峰）。
        if (map.size() > 8192) {
            auto it = map.begin();
            for (int ev = 0; ev < 2048 && it != map.end(); ++ev) it = map.erase(it);
        }
        map.emplace(k, v);
    }
    void clear()
    {
        std::lock_guard<std::mutex> lk(mtx);
        map.clear();
    }
};
WidthCache& width_cache()
{
    // 故意永不析构（进程退出时由系统回收）：FontLibrary 是更早构造的静态对象，
    // 它的析构函数里会调 clear_width_cache()；若本表先被销毁，那就是对已析构容器
    // 的调用 —— 实测表现为 main 返回后 execute_onexit_table 阶段 0xC0000374。
    static WidthCache* cache = new WidthCache();
    return *cache;
}

std::string width_key(const SdlFontRec& rec, const char* text, std::size_t n)
{
    std::string key = rec.cache_prefix;
    if (key.empty()) {
        // 未走 register_font 的记录（测试/内部构造）也要有稳定键。
        key = std::to_string(reinterpret_cast<std::uintptr_t>(rec.base)) + '|' + std::to_string(rec.size) +
              '|' + std::to_string(static_cast<int>(rec.letter_spacing * 64.0f + 0.5f));
    }
    key.push_back('|');
    key.append(text, n);
    return key;
}

} // namespace

float SdlFontRec::advance_css(const char* text, std::size_t n) const
{
    if (!text || n == 0) return 0.0f;
    const std::string key = width_key(*this, text, n);
    if (const float* hit = width_cache().find(key)) return *hit;

    float w = 0.0f;
    std::uint32_t prev_cp = 0;
    auto segs = plan_segments(*this, text, n);
    if (segs.empty()) {
        w = advance_sum_css(base, text, n, size, letter_spacing, prev_cp);
    } else {
        for (const auto& seg : segs)
            w += advance_sum_css(seg.face ? seg.face : base, text + seg.begin,
                                 seg.end - seg.begin, size, letter_spacing, prev_cp);
    }
    width_cache().put(key, w);
    return w;
}

float SdlFontRec::advance_css(std::uint32_t cp) const
{
    char buf[4];
    std::size_t n = 1;
    if (cp < 0x80) {
        buf[0] = static_cast<char>(cp);
    } else if (cp < 0x800) {
        buf[0] = static_cast<char>(0xC0 | (cp >> 6));
        buf[1] = static_cast<char>(0x80 | (cp & 0x3F));
        n = 2;
    } else if (cp < 0x10000) {
        buf[0] = static_cast<char>(0xE0 | (cp >> 12));
        buf[1] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        buf[2] = static_cast<char>(0x80 | (cp & 0x3F));
        n = 3;
    } else {
        buf[0] = static_cast<char>(0xF0 | (cp >> 18));
        buf[1] = static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        buf[2] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        buf[3] = static_cast<char>(0x80 | (cp & 0x3F));
        n = 4;
    }
    return advance_css(buf, n);
}

int SdlFontRec::advance_css_px(const char* text, std::size_t n) const
{
    return static_cast<int>(std::ceil(advance_css(text, n)));
}

int SdlFontRec::advance_css_px(std::uint32_t cp) const
{
    return static_cast<int>(std::ceil(advance_css(cp)));
}

void clear_width_cache() { width_cache().clear(); }

// 「系统字体可用」探测：UI 与正文都至少要有一个能覆盖拉丁 + CJK 的字面。
// fontconfig 配置损坏、字体目录被清空、字体文件全被占用等情况下这里返回 false，
// 由 App 层决定降级（画可辨识的纯色窗口 + 诊断日志），而不是让用户对着白窗口。
bool has_usable_font()
{
    // 测试/取证开关：强制走「字体不可用」分支，让降级路径成为被验证过的路径，
    // 而不是「写了但从没跑到」。生产构建不受影响（环境变量缺省即正常探测）。
    if (const char* f = std::getenv("SR_TEST_NO_FONT")) {
        if (f[0] && std::string(f) != "0") return false;
    }
    return fallback_face_cp(U'A') != nullptr && fallback_face_cp(0x4E2Du) != nullptr;
}

} // namespace sdl_detail
} // namespace render
