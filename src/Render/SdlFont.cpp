// ============================================================
// SdlFont.cpp —— SDL 后端字体库/注册表/shaping/回退（FreeType+HarfBuzz+fontconfig）
// ============================================================
#include "SdlFont.h"
#include "FontConfig.h"

#include <algorithm>
#include <atomic>
#include <limits>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <system_error>

#include <fontconfig/fontconfig.h>

#ifdef _WIN32
#include <windows.h>
#endif

#include "../Platform/Platform.h"   // plat::fs_path_from_utf8（UTF-8 路径）

namespace render {
namespace sdl_detail {

// ---- fontconfig 全局缓存 ----
// FcInitLoadConfigAndFonts 会扫描全部系统字体，开销极大；进程级只加载一次。
// 码点→回退字面缓存：同一码点只做一次 fontconfig 覆盖匹配。
namespace {
std::mutex g_fc_mtx;
FcConfig* g_fc_cfg = nullptr;
std::unordered_map<std::uint32_t, FT_Face> g_cp_face_cache;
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

    // Check codepoint cache (lock g_fc_mtx only)
    {
        std::lock_guard<std::mutex> lk(g_fc_mtx);
        auto it = g_cp_face_cache.find(cp);
        if (it != g_cp_face_cache.end()) return it->second ? it->second : rec.base;
    }

    // Fontconfig matching (lock g_fc_mtx only)
    FcConfig* cfg = fc_config();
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
            // Lock g_ft_mtx for system_face (consistent ordering: g_fc_mtx released before g_ft_mtx)
            found = system_face(reinterpret_cast<const char*>(fpath), idx);
        }
        FcPatternDestroy(match);
    }

    // Update cache (lock g_fc_mtx only)
    {
        std::lock_guard<std::mutex> lk(g_fc_mtx);
        g_cp_face_cache.emplace(cp, found);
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

void set_face_size(FT_Face face, float px)
{
    FaceLease lease = lease_face(face);
    if (!lease) return;
    FT_Set_Pixel_Sizes(lease.face, 0, static_cast<FT_UInt>(px + 0.5f));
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
    if (FT_Set_Pixel_Sizes(lease.face, 0, static_cast<FT_UInt>(px + 0.5f)) != 0) return false;
    if (!lease.face->size) return false;
    if (ascender) *ascender = static_cast<float>(lease.face->size->metrics.ascender) / 64.0f;
    if (descender) *descender = static_cast<float>(lease.face->size->metrics.descender) / 64.0f;
    return true;
}

bool glyph_ink_metrics(FT_Face face, FT_UInt glyph, float px, float* height, float* bearing_y)
{
    FaceLease lease = lease_face(face);
    if (!lease) return false;
    if (FT_Set_Pixel_Sizes(lease.face, 0, static_cast<FT_UInt>(px + 0.5f)) != 0) return false;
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

float shape_width(FT_Face face, const char* text, std::size_t n, float px)
{
    if (!face || !text || n == 0) return 0.0f;
    // HarfBuzz 的 FT 后端会直接调用 FreeType 加载/度量 face；这里用本线程克隆面，
    // 因此不需要全局锁（旧实现在此处把整套 shaping 串行化）。
    FaceLease lease = lease_face(face);
    if (!lease) return 0.0f;
    FT_Set_Pixel_Sizes(lease.face, 0, static_cast<FT_UInt>(px + 0.5f));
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
        FT_Set_Pixel_Sizes(face, 0, static_cast<FT_UInt>(px + 0.5f));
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
        return &res.first->second;
    }
};

GlyphCache& glyph_cache() {
    static GlyphCache cache;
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
