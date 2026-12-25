// ============================================================
// SdlFont.cpp —— SDL 后端字体库/注册表/shaping/回退（FreeType+HarfBuzz+fontconfig）
// ============================================================
#include "SdlFont.h"
#include "FontConfig.h"
#include "TextBreak.h"   // is_cjk_latin_boundary：字形对间隙的判据

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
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

#include "../Platform/CachePolicy.h"   // mem::policy::kGlyph：字形缓存的自身上界
#include "../Platform/Platform.h"    // plat::fs_path_from_utf8（UTF-8 路径）
#include "../Platform/MemoryBudget.h"   // 字形缓存向预算申报占用（只申报，不淘汰）

namespace render {
namespace sdl_detail {

// ---- SIMP-22 渲染浪费审计计数（累积、取走即清零；定义必须在首个使用点之前）----
// 量化「一次绘制要重做多少文本整形工作」：plan_segments 无文本缓存、covering_face
// 每次先取 g_ft_mutex 做 charmap 查询，这两项都在每次 draw_text 里重跑。
static std::atomic<long long> g_shape_calls{0};
static std::atomic<long long> g_shape_codepoints{0};
static std::atomic<long long> g_cover_lookups{0};
static std::atomic<long long> g_cover_fc_matches{0};
static std::atomic<long long> g_draw_text_calls{0};

// ---- SIMP-50：首帧 text 段分段计时（SR_TEXT_PROF=1 才累加；关掉时只剩一次静态布尔判断）----
namespace {
struct TpAtom {
    std::atomic<long long> v{0};
    void add(long long d) { v.fetch_add(d, std::memory_order_relaxed); }
};
struct TpCounters {
    TpAtom cover_n, cover_ns, cover_lock_ns, cover_fc;
    TpAtom lease_n, lease_lock_ns;
    TpAtom glyph_n, glyph_hit, glyph_miss, raster_n, raster_ns;
};
TpCounters g_tpc;
thread_local bool t_in_text_draw = false;

inline long long ns_since(std::chrono::steady_clock::time_point t0)
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now() - t0)
        .count();
}
inline bool tp_counting() { return text_path_prof_on() && t_in_text_draw; }
} // namespace

static bool backend_trace_on_ft() { static const bool on = std::getenv("SR_BACKEND_TRACE") != nullptr; return on; }
bool text_path_prof_on()
{
    static const bool on = [] {
        const char* v = std::getenv("SR_TEXT_PROF");
        return v && *v && std::strcmp(v, "0") != 0;
    }();
    return on;
}

TextDrawScope::TextDrawScope() : prev(t_in_text_draw) { t_in_text_draw = true; }
TextDrawScope::~TextDrawScope() { t_in_text_draw = prev; }

TextPathStats take_text_path_stats()
{
    TextPathStats s;
    s.cover_n = g_tpc.cover_n.v.exchange(0);
    s.cover_ms = double(g_tpc.cover_ns.v.exchange(0)) / 1.0e6;
    s.cover_lock_ms = double(g_tpc.cover_lock_ns.v.exchange(0)) / 1.0e6;
    s.cover_fc = g_tpc.cover_fc.v.exchange(0);
    s.lease_n = g_tpc.lease_n.v.exchange(0);
    s.lease_lock_ms = double(g_tpc.lease_lock_ns.v.exchange(0)) / 1.0e6;
    s.glyph_n = g_tpc.glyph_n.v.exchange(0);
    s.glyph_hit = g_tpc.glyph_hit.v.exchange(0);
    s.glyph_miss = g_tpc.glyph_miss.v.exchange(0);
    s.raster_n = g_tpc.raster_n.v.exchange(0);
    s.raster_ms = double(g_tpc.raster_ns.v.exchange(0)) / 1.0e6;
    return s;
}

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
// 字面身份序号：register_source() 分配，写进 face->generic.data（克隆面建面时继承）。
// 指针会被复用，序号不会——按面索引的缓存（字形位图）用它当身份。
std::atomic<std::uint64_t> g_face_serial{0};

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
    // 字形位图缓存同理：键里的面序号会随重建变化，这里把空间也一并回收。
    clear_glyph_cache();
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
    // 逐码点/覆盖匹配两张表只借用 FT_Face（所有权在上面两个容器），面已销毁 ⇒
    // 必须一并清空，否则显式 release 后再取回退字面会拿到已释放的指针（F1 同族）。
    g_cp_face_cache.clear();
    g_cov_face_cache.clear();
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
    if (backend_trace_on_ft()) {
        std::fprintf(stderr, "[fc] match family='%s' ok=%d file='%s'\n",
                     family.c_str(), ok ? 1 : 0, file.c_str());
        std::fflush(stderr);
    }
    return ok;
}

std::string FontLibrary::resolve_family(const std::vector<std::string>& candidates, bool bold,
                                        bool italic)
{
    FcConfig* cfg = fc_config();
    if (!cfg) return std::string();
    const auto norm = [](const std::string& s) {
        std::string out;
        for (char c : s) {
            if (c == ' ' || c == '\t') continue;
            out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        return out;
    };
    for (const std::string& fam : candidates) {
        if (fam.empty()) continue;
        FcPattern* pat = FcPatternCreate();
        FcPatternAddString(pat, FC_FAMILY, reinterpret_cast<const FcChar8*>(fam.c_str()));
        FcPatternAddInteger(pat, FC_WEIGHT, bold ? FC_WEIGHT_BOLD : FC_WEIGHT_REGULAR);
        FcPatternAddInteger(pat, FC_SLANT, italic ? FC_SLANT_ITALIC : FC_SLANT_ROMAN);
        FcConfigSubstitute(cfg, pat, FcMatchPattern);
        FcDefaultSubstitute(pat);
        FcResult res;
        FcPattern* match = FcFontMatch(cfg, pat, &res);
        FcPatternDestroy(pat);
        bool exists = false;
        if (match) {
            FcChar8* got = nullptr;
            if (FcPatternGetString(match, FC_FAMILY, 0, &got) == FcResultMatch && got)
                exists = norm(reinterpret_cast<const char*>(got)) == norm(fam);
            FcPatternDestroy(match);
        }
        if (exists) return fam;
    }
    return std::string();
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

namespace {
// 中西文间隙（CSS px，进程级；0 = 关）。只在这里存一份：测量（advance_sum_css）与绘制
// （SdlBackend）都读它，避免「盒宽不含间隙、笔位含间隙」的两套口径。
float g_cjk_latin_gap_px = 0.0f;
// 间隙的键标签（百分位取整，如 "g0000"）。进 width_key：键必须覆盖所有影响步进的参数，
// 否则改设置后旧宽度会被复用，「属性生效但版式不动」。
std::string g_gap_tag = "g0000";
} // namespace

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
    if (text_path_prof_on()) g_cover_lookups.fetch_add(1, std::memory_order_relaxed);
    const bool tp = tp_counting();
    const auto tp_t0 = tp ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    struct TpAdd { bool on; std::chrono::steady_clock::time_point t0;
        ~TpAdd() { if (on) g_tpc.cover_ns.add(ns_since(t0)); } } tp_add{tp, tp_t0};
    if (tp) g_tpc.cover_n.add(1);
    // FT_Face 不是线程安全的：与 set_face_size/加载字形等其他线程共享字面时，
    // 查 charmap 也必须在 g_ft_mtx 下进行。
    {
        auto tw0 = tp ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        std::lock_guard<std::recursive_mutex> lk(g_ft_mtx);
        if (tp) g_tpc.cover_lock_ns.add(ns_since(tw0));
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

    g_cover_fc_matches.fetch_add(1, std::memory_order_relaxed);
    if (tp_counting()) g_tpc.cover_fc.add(1);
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
    // 同一个面被重复登记（每章重新登记内存字体）时沿用原序号：序号只表示"是哪个面"，
    // 换了新序号会让该面的全部字形位图白白失效一次。
    auto it = sources.find(face);
    if (it != sources.end() && it->second.serial != 0) {
        src.serial = it->second.serial;
    } else {
        src.serial = g_face_serial.fetch_add(1, std::memory_order_relaxed) + 1;
    }
    // 身份写进 FreeType 的用户字段：读身份是逐字形热路径，不能每次都加锁查表。
    // generic.data 是 FreeType 留给宿主的字段，本项目其余代码不碰。
    face->generic.data = reinterpret_cast<void*>(static_cast<std::uintptr_t>(src.serial));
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
    // 克隆面与 canonical 是同一个面：继承它的身份序号，否则同一个字形在两个等价面上
    // 会得到两个不同的缓存键（位图重复存两份，且跨线程命中率归零）。
    clone->generic.data = canonical->generic.data;
    pool.clone_of.emplace(canonical, clone);
    pool.last_use[canonical] = ++pool.tick;
    thread_faces.push_back(clone);
    return clone;
}

FT_Face thread_face(FT_Face canonical)
{
    if (!canonical) return nullptr;
    // 无锁命中快路径：池是 thread_local，本线程独占读写；命中克隆面后由 lease_face
    // 释放 g_ft_mtx 使用，与「未持锁使用克隆面」语义一致。文本绘制逐 run 调用这里，
    // 原实现每次都抢全局递归锁 g_ft_mtx，多线程排版+绘制时会排成长队。
    {
        TlFacePool& pool = tl_pool();
        const std::uint64_t gen = g_face_gen.load(std::memory_order_relaxed);
        if (pool.gen == gen && pool.limit != 0) {
            auto it = pool.clone_of.find(canonical);
            if (it != pool.clone_of.end()) {
                pool.last_use[canonical] = ++pool.tick;
                return it->second;
            }
        }
    }
    const bool tp = tp_counting();
    const auto tw0 = tp ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    {
        std::lock_guard<std::recursive_mutex> lk(g_ft_mtx);
        if (tp) {
            g_tpc.lease_n.add(1);
            g_tpc.lease_lock_ns.add(ns_since(tw0));
        }
        return font_library().thread_face_locked(canonical);
    }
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
namespace {
std::unordered_map<FT_Face, long>& char_size_cache()
{
    static thread_local std::unordered_map<FT_Face, long> m;
    return m;
}
} // namespace

bool set_size(FT_Face face, float px)
{
    if (!face || !(px > 0.0f)) return false;
    const long height26 = std::lround(static_cast<double>(px) * 64.0);
    auto& m = char_size_cache();
    auto it = m.find(face);
    if (it != m.end() && it->second == height26) return true;
    if (FT_Set_Char_Size(face, 0, height26, 72, 72) != 0) return false;
    m[face] = height26;
    return true;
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

bool glyph_ink_box(FT_Face face, FT_UInt glyph, float px, float* left, float* top,
                   float* right, float* bottom, bool hint)
{
    FaceLease lease = lease_face(face);
    if (!lease) return false;
    if (!set_size(lease.face, px)) return false;
    // 必须取**轮廓**度量：带内嵌点阵的字面（如 MingLiU）在 FT_LOAD_DEFAULT 下会命中
    // 点阵 strike，metrics 变成整格（width=height=em、bearingY=ascent），看起来像
    // .notdef 的方框——竖排句读据此定位就会按一个不存在的墨迹平移。全角空格这类
    // 本就无墨迹的字形轮廓为空，这里一并返回 false（调用方必须按「量不到」处理）。
    // hint：与栅格同口径（栅格 = FT_LOAD_RENDER，默认带 hinting）。NO_BITMAP 必须留，
    // 否则带内嵌点阵的字面会命中整格 strike。
    const int load_flags = hint ? static_cast<int>(FT_LOAD_NO_BITMAP)
                                : static_cast<int>(FT_LOAD_NO_BITMAP | FT_LOAD_NO_HINTING);
    if (FT_Load_Glyph(lease.face, glyph, load_flags) != 0)
        return false;
    const FT_Glyph_Metrics& m = lease.face->glyph->metrics;
    if (m.width <= 0 || m.height <= 0) return false;
    const float l = static_cast<float>(m.horiBearingX) / 64.0f;
    const float t = -static_cast<float>(m.horiBearingY) / 64.0f;
    if (left) *left = l;
    if (top) *top = t;
    if (right) *right = l + static_cast<float>(m.width) / 64.0f;
    if (bottom) *bottom = t + static_cast<float>(m.height) / 64.0f;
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
    static thread_local std::unordered_map<LinearAdvanceKey, float, LinearAdvanceHash> cache;
    const LinearAdvanceKey key{canonical, glyph, static_cast<int>(css_px * 64.0f + 0.5f)};
    const auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    FT_Face face = thread_face(canonical);
    if (!face) face = canonical;
    FT_Set_Pixel_Sizes(face, 0, static_cast<FT_UInt>(css_px + 0.5f));
    char_size_cache().erase(face);
    FT_Fixed advance = 0;
    const float value = FT_Get_Advance(face, glyph, FT_LOAD_NO_HINTING, &advance) == 0
        ? static_cast<float>(advance) / 65536.0f : 0.0f;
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

void set_cjk_latin_gap_px(float px)
{
    const float v = px > 0.0f ? px : 0.0f;
    if (std::fabs(v - g_cjk_latin_gap_px) < 1e-4f) return;
    g_cjk_latin_gap_px = v;
    g_gap_tag = "g" + std::to_string(static_cast<int>(v * 100.0f + 0.5f));
}

float cjk_latin_gap_px() { return g_cjk_latin_gap_px; }

// 夜间图片调暗增益：进程级单值（绘制线程每次取一次，不逐像素读原子）。
static int g_image_dim_gain = 255;
void set_image_dim_gain(int gain) { g_image_dim_gain = std::clamp(gain, 0, 255); }
int image_dim_gain() { return g_image_dim_gain; }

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

namespace {
int encode_utf8_cp(std::uint32_t cp, char* out)
{
    if (cp < 0x80) { out[0] = static_cast<char>(cp); return 1; }
    if (cp < 0x800) {
        out[0] = static_cast<char>(0xC0 | (cp >> 6));
        out[1] = static_cast<char>(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = static_cast<char>(0xE0 | (cp >> 12));
        out[1] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out[2] = static_cast<char>(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = static_cast<char>(0xF0 | (cp >> 18));
    out[1] = static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
    out[2] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
    out[3] = static_cast<char>(0x80 | (cp & 0x3F));
    return 4;
}
} // namespace

bool vertical_alternate_glyph(FT_Face face, std::uint32_t cp, float px, FT_UInt* out_glyph)
{
    if (!face || !out_glyph || cp == 0) return false;
    const float size = px > 0.0f ? px : 16.0f;
    FaceLease lease = lease_face(face);
    if (!lease) return false;
    if (!set_size(lease.face, size)) return false;
    hb_font_t* hb_font = hb_font_for(lease.face, static_cast<int>(size * 64.0f + 0.5f));
    if (!hb_font) return false;
    hb_buffer_t* buf = tl_hb_buffer();
    if (!buf) return false;
    char utf8[8];
    const int n = encode_utf8_cp(cp, utf8);
    // 基准：默认特性（水平方向）下的字形
    hb_buffer_clear_contents(buf);
    hb_buffer_add_utf8(buf, utf8, n, 0, n);
    hb_buffer_guess_segment_properties(buf);
    hb_shape(hb_font, buf, nullptr, 0);
    unsigned int len = 0;
    hb_glyph_info_t* info = hb_buffer_get_glyph_infos(buf, &len);
    const FT_UInt base = len > 0 ? info[0].codepoint : 0;
    // 打开 vert / vrt2 特性再 shaping 一次，看字形是否被替换
    hb_buffer_clear_contents(buf);
    hb_buffer_add_utf8(buf, utf8, n, 0, n);
    hb_buffer_guess_segment_properties(buf);
    hb_feature_t feats[2] = {
        {HB_TAG('v', 'e', 'r', 't'), 1, 0, HB_FEATURE_GLOBAL_END},
        {HB_TAG('v', 'r', 't', '2'), 1, 0, HB_FEATURE_GLOBAL_END},
    };
    hb_shape(hb_font, buf, feats, 2);
    info = hb_buffer_get_glyph_infos(buf, &len);
    const FT_UInt alt = len > 0 ? info[0].codepoint : 0;
    hb_buffer_clear_contents(buf);
    if (alt != 0 && alt != base) {
        *out_glyph = alt;
        return true;
    }
    return false;
}

reading::VerticalFormResult resolve_vertical_glyph_form(const SdlFontRec& rec, std::uint32_t cp)
{
    reading::VerticalFormResult out;
    if (!reading::is_cjk_punctuation(cp)) return out;
    FT_Face face = font_library().covering_face(rec, cp);
    if (!face) face = rec.base;
    FT_UInt alt = 0;
    if (face && vertical_alternate_glyph(face, cp, rec.size > 0.0f ? rec.size : 16.0f, &alt)) {
        out.cp = cp;
        out.glyph = alt;
        out.form = 1;
        return out;
    }
    const std::uint32_t form_cp = reading::vertical_punct_form(cp);
    if (form_cp) {
        FT_Face f2 = font_library().covering_face(rec, form_cp);
        if (f2 && char_index(f2, form_cp) != 0) {
            out.cp = form_cp;
            out.form = 2;
            return out;
        }
    }
    if (reading::is_vertical_rotatable_punct(cp)) {
        out.cp = cp;
        out.form = 3;
        return out;
    }
    return out;
}

// ---- 字形位图缓存 ----
namespace {

// 栅格化口径：进 key。**改变这里的标志就是改变位图**，所以它必须是键的一部分，
// 否则同字号的两条加载路径（带/不带 NO_BITMAP）会互相借位图。
constexpr unsigned kGlyphLoadFlags = FT_LOAD_RENDER | FT_LOAD_NO_BITMAP;

// 面身份 =（登记序号, 面代际）。序号在 register_source 时分配并写进 face->generic.data，
// 克隆面建面时继承它。为什么不用 FT_Face 指针：指针会在 release_all()/克隆池淘汰后
// 被重新分配到同一地址，指针相等**不等于**同一个面——只按指针做键会让新面命中旧位图
// （串字形），这是本缓存最隐蔽的一条缺陷。代际号在字面重建后递增，旧键一律不得命中。
struct FaceIdentity {
    std::uint64_t serial = 0;
    std::uint64_t generation = 0;
};

FaceIdentity face_identity(FT_Face face)
{
    FaceIdentity id;
    id.serial = reinterpret_cast<std::uintptr_t>(face->generic.data);
    if (id.serial == 0)   // 未登记来源的字面：退回指针值，靠代际区分重建
        id.serial = reinterpret_cast<std::uintptr_t>(face);
    id.generation = g_face_gen.load(std::memory_order_relaxed);
    return id;
}

} // namespace

// GlyphKey 放在具名作用域里（而不是上面的匿名命名空间）只是为了能给 std::hash 做
// 特化——BoundedLruCache 内部是 std::unordered_map<K, …>，没有特化就编不过。
// 它只在本 .cpp 里声明，仍是实现细节。
struct GlyphKey {
    std::uint64_t face_serial = 0;
    std::uint64_t face_gen = 0;
    FT_UInt glyph = 0;
    int size_q = 0;        // 字号（px×64 量化）
    unsigned flags = 0;    // 栅格化标志（见 kGlyphLoadFlags）
    bool operator==(const GlyphKey& o) const {
        return face_serial == o.face_serial && face_gen == o.face_gen && glyph == o.glyph &&
               size_q == o.size_q && flags == o.flags;
    }
    std::size_t hash() const {
        std::uint64_t h = face_serial * 0x9E3779B97F4A7C15ull;
        h ^= face_gen * 0xC2B2AE3D27D4EB4Full;
        h ^= static_cast<std::uint64_t>(glyph) * 0x165667B19E3779F9ull;
        h ^= static_cast<std::uint64_t>(static_cast<unsigned>(size_q)) << 17;
        h ^= static_cast<std::uint64_t>(flags) << 29;
        return static_cast<std::size_t>(h ^ (h >> 32));
    }
};

} // namespace sdl_detail
} // namespace render

namespace std {
template <>
struct hash<render::sdl_detail::GlyphKey> {
    std::size_t operator()(const render::sdl_detail::GlyphKey& k) const noexcept { return k.hash(); }
};
} // namespace std

namespace render {
namespace sdl_detail {
namespace {

// 命中/未命中累计（多处线程都会走到，用原子累加；取走即清零）。
std::atomic<long long> g_glyph_lookups{0};
std::atomic<long long> g_glyph_misses{0};

// 全进程唯一一份 LRU（BoundedLruCache）：按**字节**上界淘汰，budgeted=false 表示
// 不进总内存预算、只挂自己的上界（口径见 CachePolicy.h 的 kGlyph）。
// 值是 shared_ptr：淘汰只让缓存丢引用，调用方手上那份仍然有效——裸指针版本正是
// 「不能淘汰」的历史原因（erase 后锁外解引用即 UAF）。
using GlyphCacheStore = mem::BoundedLruCache<GlyphKey, CachedGlyphPtr>;

void glyph_cache_trace_arm();   // 定义在下方字形缓存一节的末尾

GlyphCacheStore& glyph_cache()
{
    // 有意泄漏：FontLibrary::release_all() 会回头调 clear_glyph_cache()，而静态对象的
    // 析构顺序与构造顺序相反——函数内 static 的缓存会先于 FontLibrary 析构，
    // 于是退出期那次清理落在已销毁的对象上（实测：TEST 全部 PASS 后在退出时 SIGSEGV）。
    // 与 mem::MemoryBudget 同样的处理：它必须比所有字面活得久。
    static GlyphCacheStore* cache = [] {
        GlyphCacheStore* c = new GlyphCacheStore("sdl-glyph", mem::policy::kGlyph);
        glyph_cache_trace_arm();   // SR_MEM_TRACE=1 时登记退出期那一行
        return c;
    }();
    return *cache;
}

// 位图字节口径：只报位图（不混 advance map 之类的簿记开销），与 SR_MEM_TRACE 对齐。
std::size_t glyph_bytes_of(const CachedGlyph& cg) { return cg.bitmap.capacity(); }

std::atomic<long long> g_glyph_raster_us{0};
std::atomic<long long> g_glyph_raster_n{0};

CachedGlyphPtr rasterize(FT_Face face, FT_UInt glyph, float px)
{
    const auto t0 = std::chrono::steady_clock::now();
    const bool tp = tp_counting();
    struct TpRaster { bool on; std::chrono::steady_clock::time_point t0;
        ~TpRaster() { if (on) { g_tpc.raster_ns.add(ns_since(t0)); g_tpc.raster_n.add(1); } } }
        tp_raster{tp, t0};
    struct ScopedAdd {
        std::atomic<long long>& us;
        std::atomic<long long>& n;
        std::chrono::steady_clock::time_point t0;
        ~ScopedAdd() {
            const auto d = std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - t0).count();
            us.fetch_add(static_cast<long long>(d), std::memory_order_relaxed);
            n.fetch_add(1, std::memory_order_relaxed);
        }
    } scoped{ g_glyph_raster_us, g_glyph_raster_n, t0 };
    auto cg = std::make_shared<CachedGlyph>();
    set_size(face, px);
    FT_Error gerr = FT_Load_Glyph(face, glyph, kGlyphLoadFlags);
    if (gerr != 0) gerr = FT_Load_Glyph(face, glyph, FT_LOAD_RENDER);
    if (gerr != 0) return cg;   // valid=false 也缓存：失败的字形不得每帧重试
    FT_GlyphSlot g = face->glyph;
    cg->width = g->bitmap.width;
    cg->rows = g->bitmap.rows;
    cg->bitmap_left = g->bitmap_left;
    cg->bitmap_top = g->bitmap_top;
    cg->advance_x = static_cast<float>(g->advance.x) / 64.0f;
    if (g->bitmap.buffer && cg->rows > 0 && cg->width > 0) {
        cg->pitch = cg->width;
        cg->bitmap.resize(static_cast<std::size_t>(cg->rows) * cg->width);
        if (g->bitmap.pixel_mode == FT_PIXEL_MODE_MONO) {
            for (int r = 0; r < cg->rows; ++r) {
                const std::uint8_t* src =
                    g->bitmap.buffer + static_cast<std::size_t>(r) * g->bitmap.pitch;
                std::uint8_t* dst = cg->bitmap.data() + static_cast<std::size_t>(r) * cg->width;
                for (int c = 0; c < cg->width; ++c)
                    dst[c] = (src[c >> 3] & (0x80 >> (c & 7))) ? 255 : 0;
            }
        } else {
            for (int r = 0; r < cg->rows; ++r)
                std::memcpy(cg->bitmap.data() + static_cast<std::size_t>(r) * cg->width,
                            g->bitmap.buffer + static_cast<std::size_t>(r) * g->bitmap.pitch,
                            cg->width);
        }
    }
    cg->valid = true;
    return cg;
}

void clear_glyph_cache_impl() { glyph_cache().clear(); }

} // namespace

void clear_glyph_cache() { clear_glyph_cache_impl(); }

mem::CacheSnapshot glyph_cache_snapshot() { return glyph_cache().cache_stats(); }

std::size_t face_registry_count()
{
    std::lock_guard<std::recursive_mutex> lk(g_ft_mtx);
    return font_library().sources.size();
}

GlyphRasterStats take_glyph_raster_stats()
{
    GlyphRasterStats s;
    s.ms = static_cast<double>(g_glyph_raster_us.exchange(0, std::memory_order_relaxed)) / 1000.0;
    s.count = g_glyph_raster_n.exchange(0, std::memory_order_relaxed);
    return s;
}

namespace {
// SR_MEM_TRACE=1 时的退出期一行：字形缓存**不挂在总预算表里**（budgeted=false，
// 见 CachePolicy 的约定），所以 MemoryBudget 的 dump 里看不到它。它现在是最大一块
// 不受总预算管的缓存，"看不见"等于没法判断它是否失控，因此单独打一行同格式的。
// 缓存对象本身是故意泄漏的，退出期仍有效；FontLibrary 也可能在它之后才析构，
// 那时缓存已被 release_all 清空，打印 0 也是真实值。
void glyph_cache_trace_at_exit()
{
    const mem::CacheSnapshot s = glyph_cache().cache_stats();
    std::fprintf(stderr, "[mem] glyph bytes=%.1fMB cap=%.1fMB evicts=%llu hits=%llu misses=%llu\n",
                 double(s.bytes) / (1024.0 * 1024.0), double(s.cap) / (1024.0 * 1024.0),
                 static_cast<unsigned long long>(s.evicts),
                 static_cast<unsigned long long>(s.hits),
                 static_cast<unsigned long long>(s.misses));
    std::fflush(stderr);
}

void glyph_cache_trace_arm()
{
    static const bool armed = [] {
        const char* v = std::getenv("SR_MEM_TRACE");
        const bool on = v && *v && std::strcmp(v, "0") != 0;
        if (on) std::atexit(&glyph_cache_trace_at_exit);
        return on;
    }();
    (void)armed;
}
} // namespace

ShapeCallStats take_shape_call_stats()
{
    ShapeCallStats s;
    s.shape_calls = g_shape_calls.exchange(0, std::memory_order_relaxed);
    s.shape_codepoints = g_shape_codepoints.exchange(0, std::memory_order_relaxed);
    s.cover_lookups = g_cover_lookups.exchange(0, std::memory_order_relaxed);
    s.cover_fc_matches = g_cover_fc_matches.exchange(0, std::memory_order_relaxed);
    s.draw_text_calls = g_draw_text_calls.exchange(0, std::memory_order_relaxed);
    return s;
}

void note_draw_text_call()
{
    g_draw_text_calls.fetch_add(1, std::memory_order_relaxed);
}

GlyphCacheStats take_glyph_cache_stats()
{
    GlyphCacheStats s;
    s.lookups = g_glyph_lookups.exchange(0, std::memory_order_relaxed);
    s.misses = g_glyph_misses.exchange(0, std::memory_order_relaxed);
    return s;
}

CachedGlyphPtr get_glyph(FT_Face face, FT_UInt glyph, float px)
{
    if (!face) return nullptr;
    const bool tp = tp_counting();
    if (tp) g_tpc.glyph_n.add(1);
    // 键 = 面身份 + 字形 + 字号 + 栅格化标志。三者缺一都会串：
    //   去掉面身份 → 面重建/指针复用后拿到旧面位图；
    //   去掉字号   → 小字号位图被大字号借用（糊字）；
    //   去掉标志   → 两条加载路径互相借位图。
    const FaceIdentity id = face_identity(face);
    const GlyphKey key{ id.serial, id.generation, glyph,
                        static_cast<int>(px * 64.0f + 0.5f), kGlyphLoadFlags };
    FaceLease lease = lease_face(face);
    if (!lease) return nullptr;
    g_glyph_lookups.fetch_add(1, std::memory_order_relaxed);
    CachedGlyphPtr hit;
    // 锁序：ft → glyph（租约退化为共享 canonical 时持 ft 锁，再进缓存）。
    if (glyph_cache().get(key, hit)) {
        if (tp) g_tpc.glyph_hit.add(1);
        return hit;
    }
    if (tp) g_tpc.glyph_miss.add(1);
    g_glyph_misses.fetch_add(1, std::memory_order_relaxed);
    // 栅格化在缓存锁**之外**：FT 面是线程本地的，慢活不该串行化整个缓存。
    // 同一字形被两线程同时栅格化时后写覆盖先写，两份内容相同，无副作用。
    CachedGlyphPtr made = rasterize(lease.face, glyph, px);
    glyph_cache().put(key, made, glyph_bytes_of(*made));
    return made;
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

// 文本墨迹包围盒：逐码点取该字面（含 CSS 回退链，与绘制同源）的字形 ink box，
// 按 advance 累加笔位后并集。**这是数学排版里「盒 ≠ 墨迹」的唯一出口**：
// 数学间隔/根号顶线右端/重音贴合都必须按墨迹量（SIMP-52 实测按 ascent 量时
// √x 与 √A 的间隙差 0.300em）。
bool text_ink_box(litehtml::uint_ptr font, const char* text, float /*px*/,
                  float* left, float* top, float* right, float* bottom)
{
    if (!left || !top || !right || !bottom) return false;
    const std::shared_ptr<const SdlFontRec> rec = lookup_font(font);
    if (!rec || !text || !*text) return false;
    const float em = rec->size;
    if (em <= 0.0f) return false;

    const std::size_t n = std::strlen(text);
    auto segs = plan_segments(*rec, text, n);
    bool any = false;
    float pen = 0.0f;
    float l = 0.0f, t = 0.0f, r = 0.0f, b = 0.0f;

    auto accumulate = [&](FT_Face face, const char* seg_text, std::size_t seg_len) {
        if (!face) return;
        for (std::size_t i = 0; i < seg_len;) {
            std::uint32_t cp = 0;
            const std::size_t adv = utf8_next_cp(seg_text, seg_len, i, &cp);
            const FT_UInt gi = char_index(face, cp);
            float kl = 0, kt = 0, kr = 0, kb = 0;
            const bool has_ink = gi != 0 &&
                glyph_ink_box(face, gi, em, &kl, &kt, &kr, &kb, /*hint=*/true);
            if (has_ink) {
                // glyph_ink_box 的 y 向下为正、相对基线；笔位偏移后并入并集
                const float gl = pen + kl, gr = pen + kr;
                const float gt = kt, gb = kb;
                if (!any) { l = gl; r = gr; t = gt; b = gb; any = true; }
                else {
                    l = std::min(l, gl); r = std::max(r, gr);
                    t = std::min(t, gt); b = std::max(b, gb);
                }
            }
            pen += rec->advance_css(cp);
            i += adv;
        }
    };

    if (segs.empty()) {
        accumulate(rec->base, text, n);
    } else {
        for (const auto& seg : segs)
            accumulate(seg.face ? seg.face : rec->base, text + seg.begin, seg.end - seg.begin);
    }
    if (!any) return false;
    *left = l; *top = t; *right = r; *bottom = b;
    return true;
}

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
    if (text_path_prof_on()) g_shape_calls.fetch_add(1, std::memory_order_relaxed);
    FontLibrary& lib = font_library();

    // 先整段解码：中文标点是否跟随汉字取决于**邻接**码点，逐码点原地决定看不到后一个字符。
    struct Decoded { std::size_t begin; std::size_t end; std::uint32_t cp; };
    static thread_local std::vector<Decoded> cps;
    cps.clear();
    cps.reserve(n);
    for (std::size_t i = 0; i < n; ) {
        std::uint32_t cp = 0;
        const std::size_t adv = utf8_next_cp(text, n, i, &cp);
        cps.push_back(Decoded{i, i + adv, cp});
        i += adv;
        if (text_path_prof_on()) g_shape_codepoints.fetch_add(1, std::memory_order_relaxed);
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
            // … — “ ” ‘ ’：**最近的非空白邻居**是 CJK 才跟随汉字；英文书里保持西文字形。
            // 跳过空白是必须的：`他说 “good”` 的开引号左邻是空格，按字节邻接判定会漏掉
            // 中文上下文，引号退成半角（实测 8.2 px 而不是 1 em）。
            std::uint32_t prev = 0, next = 0;
            for (std::size_t j = k; j-- > 0;) {
                const std::uint32_t c = cps[j].cp;
                if (c == ' ' || c == '\t' || c == '\n' || c == 0x00A0) continue;
                prev = c;
                break;
            }
            for (std::size_t j = k + 1; j < cps.size(); ++j) {
                const std::uint32_t c = cps[j].cp;
                if (c == ' ' || c == '\t' || c == '\n' || c == 0x00A0) continue;
                next = c;
                break;
            }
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
        total += glyph_step_css(face, char_index(face, cp), px, letter_spacing, prev_cp, cp,
                                g_cjk_latin_gap_px);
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
    // P2-g（审阅第 7 轮）：不把容器内指针交给锁外消费方——put() 的分片淘汰
    // 会 erase 节点，另一个线程锁外解引用 const float* 就是 UAF 读。
    bool find(const std::string& k, float& out)
    {
        std::lock_guard<std::mutex> lk(mtx);
        auto it = map.find(k);
        if (it == map.end()) return false;
        out = it->second;
        return true;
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
    key.append(g_gap_tag);        // 中西文间隙：影响步进，必须进键
    key.push_back('|');
    key.append(text, n);
    return key;
}

} // namespace

float SdlFontRec::advance_css(const char* text, std::size_t n) const
{
    if (!text || n == 0) return 0.0f;
    const std::string key = width_key(*this, text, n);
    float cached = 0.0f;
    if (width_cache().find(key, cached)) return cached;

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

// ------------------------------------------------------------
// D6：下层（Platform/Engine）入口。实现全部留在本文件（本次不搬迁实现，
// 只把**声明**下沉到 Platform/FreeTypeFaceApi.h，让包含方向单向）。
// ------------------------------------------------------------
namespace ftface {

FT_Face math_face(bool bold, bool italic) {
    return render::sdl_detail::math_face(bold, italic);
}
FT_Face fallback_face_cp(std::uint32_t cp) { return render::sdl_detail::fallback_face_cp(cp); }
FT_UInt char_index(FT_Face face, std::uint32_t cp) {
    return render::sdl_detail::char_index(face, cp);
}
void set_face_size(FT_Face face, float px) { render::sdl_detail::set_face_size(face, px); }
bool face_line_metrics(FT_Face face, float px, float* ascender, float* descender) {
    return render::sdl_detail::face_line_metrics(face, px, ascender, descender);
}
GlyphBitmapPtr get_glyph(FT_Face face, FT_UInt glyph, float px) {
    return render::sdl_detail::get_glyph(face, glyph, px);
}
bool match_system_face(const std::string& family, bool bold, bool italic,
                       std::string& file, int& face_index) {
    return render::sdl_detail::font_library().match_system(family, bold, italic, file, face_index);
}
FT_Face system_face(const std::string& file, int face_index) {
    return render::sdl_detail::font_library().system_face(file, face_index);
}
std::string resolve_system_family(const std::vector<std::string>& candidates, bool bold,
                                  bool italic) {
    return render::sdl_detail::font_library().resolve_family(candidates, bold, italic);
}
std::string face_family_name(FT_Face face) {
    if (!face || !face->family_name) return std::string();
    return std::string(face->family_name);
}
FaceCacheKey face_cache_key(FT_Face face) {
    if (!face) return FaceCacheKey{};
    const render::sdl_detail::FaceIdentity id = render::sdl_detail::face_identity(face);
    return FaceCacheKey{ id.serial, id.generation };
}
std::uint64_t face_generation() {
    return render::sdl_detail::g_face_gen.load(std::memory_order_relaxed);
}

} // namespace ftface
