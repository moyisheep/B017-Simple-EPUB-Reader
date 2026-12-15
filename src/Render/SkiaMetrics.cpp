// ============================================================
// SkiaMetrics.cpp —— render::IMetrics 的 Skia 实现（batch26 / 步骤 5 阶段 A）
// 字体登记表（hFont → SkiaFontRec）为本 TU 全局态：SkiaMetrics 写、
// SkiaRenderTarget 读（metrics 登记、target 查询模式）。
// Skia 134：typeface 解析统一走 SkFontMgr（MakeFromName/MakeDefault 已移除）。
//   Windows: SkFontMgr_New_DirectWrite；Linux: SkFontMgr_New_FontConfig(nullptr)。
// ============================================================
#include "SkiaMetrics.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

#include "include/core/SkData.h"
#include "include/core/SkFont.h"
#include "include/core/SkFontMetrics.h"
#include "include/core/SkFontMgr.h"
#include "include/core/SkFontStyle.h"
#include "include/core/SkFontTypes.h"
#include "include/core/SkStream.h"

#include "../Platform/Platform.h"

#if defined(_WIN32)
#include "include/ports/SkTypeface_win.h"
#else
#include "include/ports/SkFontMgr_fontconfig.h"
#endif

namespace render {

namespace {

// ---- 平台默认字体管理器（惰性单例；Skia 134 无全局 RefDefault）----
const sk_sp<SkFontMgr>& default_font_mgr()
{
    static const sk_sp<SkFontMgr> mgr = []() -> sk_sp<SkFontMgr> {
#if defined(_WIN32)
        return SkFontMgr_New_DirectWrite();
#else
        // nullptr => fontconfig 默认配置（系统字体全量可见）
        return SkFontMgr_New_FontConfig(nullptr);
#endif
    }();
    return mgr;
}

// ---- 字体族拆分（逗号分隔；去引号）----
std::vector<std::string> split_families(const std::string& src)
{
    std::vector<std::string> out;
    std::string cur;
    for (char c : src) {
        if (c == ',') {
            if (!cur.empty()) out.push_back(cur);
            cur.clear();
        } else if (c == '\'' || c == '"') {
            continue;
        } else {
            cur.push_back(c);
        }
    }
    if (!cur.empty()) out.push_back(cur);
    // 去首尾空格
    for (auto& s : out) {
        while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(s.begin());
        while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.pop_back();
    }
    return out;
}

bool icase_eq(const std::string& a, const std::string& b)
{
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) return false;
    }
    return true;
}

bool is_generic_family(const std::string& fam)
{
    static const char* const kGeneric[] = {
        "sans-serif", "serif", "monospace", "cursive", "fantasy", "system-ui"
    };
    for (const char* g : kGeneric) {
        if (icase_eq(fam.c_str(), g)) return true;
    }
    return false;
}

// DWrite/Freetype 对未安装族名的 matchFamilyStyle 可能返回非空通用回退字面
// （如 Times），若直接采用会让 font-family 链首项缺失时整页落回衬线体。
bool family_name_matches(const std::string& requested, const SkTypeface* tf)
{
    if (!tf) return false;
    SkString got;
    tf->getFamilyName(&got);
    return icase_eq(requested.c_str(), got.c_str());
}

// CJK 字体族语义判定：族名本身含 CJK 字符（雅黑/宋体…）或常见 Windows CJK
// 字体英文别名（Microsoft YaHei/SimSun/SimHei/KaiTi/FangSong/MingLiU…）。
bool is_cjk_family(const std::string& family)
{
    static const char* kCjkKeywords[] = {"yahei", "simsun", "simhei", "kaiti",
                                         "fangsong", "mingliu", "dengxian",
                                         "宋", "雅黑", "黑", "楷", "仿宋", "明"};
    std::string low = family;
    for (char& c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (const char* k : kCjkKeywords) {
        if (low.find(k) != std::string::npos) return true;
    }
    // 任意 CJK 码点（CJK 统一表意/兼容区块粗判）
    for (size_t i = 0; i < family.size();) {
        unsigned char c = static_cast<unsigned char>(family[i]);
        if (c < 0x80) { ++i; continue; }
        if ((c & 0xE0) == 0xC0) {
            std::uint32_t cp = c & 0x1F;
            int n = 1;
            while (i + n < family.size() && (static_cast<unsigned char>(family[i + n]) & 0xC0) == 0x80) {
                cp = (cp << 6) | (static_cast<unsigned char>(family[i + n]) & 0x3F);
                ++n;
            }
            if ((cp >= 0x4E00 && cp <= 0x9FFF) || (cp >= 0x3400 && cp <= 0x4DBF) ||
                (cp >= 0xF900 && cp <= 0xFAFF) || (cp >= 0x3040 && cp <= 0x30FF))
                return true;
            i += n;
        } else {
            ++i;
        }
    }
    return false;
}

SkFontStyle to_sk_style(const litehtml::font_description& descr)
{
    const int weight = std::clamp(descr.weight, 100, 900);
    SkFontStyle::Slant slant = SkFontStyle::kUpright_Slant;
    // litehtml::font_style 仅 normal/italic 两值（无 oblique），斜体统一走 kItalic_Slant
    if (descr.style == litehtml::font_style_italic) slant = SkFontStyle::kItalic_Slant;
    return SkFontStyle(weight, SkFontStyle::kNormal_Width, slant);
}

// ---- hFont 登记表 ----
struct FontRegistry
{
    // P2-13：值为 shared_ptr<SkiaFontRec>；lookup_font 按值返回共享所有权，
    // 解锁后调用方持有的副本仍保活记录，并发 erase/重哈希不会造成悬垂。
    std::unordered_map<litehtml::uint_ptr, std::shared_ptr<skia_detail::SkiaFontRec>> map;
    litehtml::uint_ptr next = 1;
};

// 进程级字体登记表/互斥锁：生命周期必须覆盖所有 litehtml 文档的析构——
// document::~document 会回调 delete_font→unregister_font（需 lock + map.erase）。
// 若用函数内 static 容器/锁，退出阶段它们可能先于持有 document 的全局 HostState
// 被析构（跨 TU 静态对象析构顺序不确定），随后 erase/lock 访问已销毁对象而触发
// c0000005（静态析构顺序导致的同类缺陷）。故改为堆上永不
// 释放的单例：函数内 static 仅持有指针（其析构不 delete 堆对象），存活到进程结束
// 由 OS 回收，彻底消除静态析构顺序灾难。
FontRegistry& font_registry()
{
    static auto* reg = new FontRegistry();
    return *reg;
}

std::shared_mutex& font_registry_mutex()
{
    static auto* mtx = new std::shared_mutex();
    return *mtx;
}

} // namespace

namespace skia_detail {

std::shared_ptr<const SkiaFontRec> lookup_font(litehtml::uint_ptr hFont)
{
    if (!hFont) return nullptr;
    std::shared_lock<std::shared_mutex> lk(font_registry_mutex());
    auto& reg = font_registry();
    auto it = reg.map.find(hFont);
    // 锁内拷贝 shared_ptr（引用计数 +1）后即解锁；返回对象生命周期独立于 map，
    // 调用方在锁外使用安全（P2-13）。
    return it == reg.map.end() ? nullptr : it->second;
}

std::string make_width_cache_key(std::uint32_t typeface_unique_id, float size_px,
                                 bool faux_bold, bool faux_italic, const char* text,
                                 std::uint32_t chain_id)
{
    // P2-3：稳定键 = 字体唯一 ID（Skia 进程内不回收复用）+ 字号 + 仿真样式 + 文本。
    // 不使用 SkTypeface 裸指针地址：typeface 释放后新对象可能复用同一地址，旧键会
    // 命中陈旧宽度（地址复用污染）。faux 标志纳入键，避免合成粗/斜体度量差异串键。
    // chain_id 纳入键：同 base 字面但 CSS 族名链不同 → 缺字分段不同，宽度必然不同。
    std::string key;
    key.reserve(48 + (text ? std::strlen(text) : 0));
    key += std::to_string(static_cast<unsigned long long>(typeface_unique_id));
    key += '|';
    key += std::to_string(size_px);
    key += '|';
    key += faux_bold ? '1' : '0';
    key += faux_italic ? '1' : '0';
    key += '|';
    key += std::to_string(chain_id);
    key += '|';
    if (text) key.append(text);
    return key;
}

std::uint32_t font_chain_id(const std::vector<sk_sp<SkTypeface>>& chain)
{
    if (chain.empty()) return 0;
    struct ChainRegistry {
        std::mutex mtx;
        std::unordered_map<std::string, std::uint32_t> ids;
        std::uint32_t next = 1;
    };
    static auto* reg = new ChainRegistry();   // 堆上永不释放：避开静态析构顺序问题
    std::string sig;
    for (const sk_sp<SkTypeface>& tf : chain) {
        if (!tf) continue;
        sig += std::to_string(static_cast<unsigned long long>(tf->uniqueID()));
        sig += ',';
    }
    if (sig.empty()) return 0;
    std::lock_guard<std::mutex> lk(reg->mtx);
    auto it = reg->ids.find(sig);
    if (it != reg->ids.end()) return it->second;
    const std::uint32_t id = reg->next++;
    reg->ids.emplace(sig, id);
    return id;
}

litehtml::uint_ptr register_font(skia_detail::SkiaFontRec rec)
{
    std::unique_lock<std::shared_mutex> lk(font_registry_mutex());
    auto& reg = font_registry();
    const litehtml::uint_ptr h = reg.next++;
    reg.map[h] = std::make_shared<skia_detail::SkiaFontRec>(std::move(rec));
    return h;
}

void unregister_font(litehtml::uint_ptr hFont)
{
    if (!hFont) return;
    std::unique_lock<std::shared_mutex> lk(font_registry_mutex());
    font_registry().map.erase(hFont);
}

void clear_font_registry()
{
    std::unique_lock<std::shared_mutex> lk(font_registry_mutex());
    auto& reg = font_registry();
    reg.map.clear();
    reg.next = 1;
}

sk_sp<SkTypeface> default_typeface(SkFontStyle style)
{
    const sk_sp<SkFontMgr>& mgr = default_font_mgr();
    if (!mgr) return nullptr;
    // matchFamilyStyle(nullptr) 在部分后端（DWrite/FontConfig）可能返回 null；
    // 先按跨平台常见具体族名解析，再退回 nullptr 默认族，避免空字面导致字形不落墨。
    for (const char* fam : {"DejaVu Sans", "Arial", "Segoe UI", "Times New Roman"}) {
        if (auto tf = mgr->matchFamilyStyle(fam, style)) return tf;
    }
    return mgr->matchFamilyStyle(nullptr, style);
}

// ---- 数学字面（STIX General，OFL）----
// 四样式进程级缓存；从 exe_dir/fonts 加载（随应用部署，不依赖系统安装）。
// 加载失败回退 default_typeface（数学符号可能缺字形，但不至于整段空白）。
namespace {
struct MathFontSet {
    sk_sp<SkTypeface> tf[2][2];   // [bold][italic]
    bool loaded = false;
    bool tried = false;
};
MathFontSet& math_font_set()
{
    static MathFontSet s;
    if (s.tried) return s;
    s.tried = true;
    const sk_sp<SkFontMgr>& mgr = default_font_mgr();
    if (!mgr) return s;
    const char* files[2][2] = {
        { "STIXGeneral-Regular.otf", "STIXGeneral-Italic.otf" },
        { "STIXGeneral-Bold.otf", "STIXGeneral-BoldItalic.otf" },
    };
    const std::string dir = plat::exe_dir() + "fonts/";
    bool any = false;
    for (int b = 0; b < 2; ++b) {
        for (int i = 0; i < 2; ++i) {
            std::ifstream f(dir + files[b][i], std::ios::binary);
            if (!f) continue;
            std::vector<std::uint8_t> bytes(
                (std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            if (bytes.empty()) continue;
            auto stream = SkMemoryStream::MakeCopy(bytes.data(), bytes.size());
            if (!stream) continue;
            s.tf[b][i] = mgr->makeFromStream(std::move(stream), 0);
            if (s.tf[b][i]) any = true;
        }
    }
    s.loaded = any;
    return s;
}
} // namespace

bool math_font_available()
{
    return math_font_set().loaded;
}

sk_sp<SkTypeface> math_typeface(SkFontStyle style)
{
    MathFontSet& s = math_font_set();
    const int b = style.weight() >= 600 ? 1 : 0;
    const int i = style.slant() != SkFontStyle::kUpright_Slant ? 1 : 0;
    if (s.tf[b][i]) return s.tf[b][i];
    if (s.tf[0][0]) return s.tf[0][0];   // 缺样式回退 regular（Skia 可仿真粗斜）
    return default_typeface(style);
}

// ---- 字形覆盖回退（按码点；batch32 的整词换字已被按码点分段取代）----
namespace {

struct DecodedCp
{
    SkUnichar cp;
    std::uint32_t begin;
    std::uint32_t end;
};

// UTF-8 解码；非法字节按单字节原样保留（交给字面自行处理，不吞字符）。
std::vector<DecodedCp> decode_utf8(const char* text, std::size_t len)
{
    std::vector<DecodedCp> out;
    out.reserve(len);
    std::size_t i = 0;
    while (i < len) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        std::uint32_t cp = c;
        int n = 1;
        if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; n = 2; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; n = 3; }
        else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; n = 4; }
        if (n > 1) {
            if (i + static_cast<std::size_t>(n) > len) { n = 1; cp = c; }
            else {
                bool ok = true;
                std::uint32_t acc = cp;
                for (int k = 1; k < n; ++k) {
                    const unsigned char cc = static_cast<unsigned char>(text[i + static_cast<std::size_t>(k)]);
                    if ((cc & 0xC0) != 0x80) { ok = false; break; }
                    acc = (acc << 6) | (cc & 0x3F);
                }
                if (ok) cp = acc; else { n = 1; cp = c; }
            }
        }
        const std::size_t next = i + static_cast<std::size_t>(n);
        out.push_back(DecodedCp{ static_cast<SkUnichar>(cp),
                                 static_cast<std::uint32_t>(i),
                                 static_cast<std::uint32_t>(next) });
        i = next;
    }
    return out;
}

// CJK/假名/谚文/全角等范围：优先走中文兜底族，避免系统回退落到日/韩文字面。
bool is_cjk_cp(SkUnichar cp)
{
    return (cp >= 0x2E80 && cp <= 0xA4CF) || (cp >= 0xAC00 && cp <= 0xD7A3) ||
           (cp >= 0xF900 && cp <= 0xFAFF) || (cp >= 0xFE30 && cp <= 0xFE4F) ||
           (cp >= 0xFF00 && cp <= 0xFFEF) || (cp >= 0x3000 && cp <= 0x30FF);
}

const char* const kCjkFamilies[] = {
    "Microsoft YaHei", "Microsoft YaHei UI", "SimSun", "PingFang SC",
    "Noto Sans CJK SC", "Noto Sans CJK", "WenQuanYi Micro Hei", "WenQuanYi Zen Hei"
};
const char* const kTypoFamilies[] = {
    "Segoe UI", "Segoe UI Symbol", "Arial", "Times New Roman", "Calibri", "Cambria",
    "DejaVu Sans", "DejaVu Serif", "Liberation Sans", "Liberation Serif",
    "Noto Sans", "Noto Serif", "Noto Sans Symbols", "Noto Sans Symbols2"
};

struct FallbackCache
{
    std::mutex mtx;
    std::unordered_map<std::uint64_t, sk_sp<SkTypeface>> by_cp;      // (baseID<<32|cp) → 字面
    std::unordered_map<std::string, sk_sp<SkTypeface>> by_family;   // 族名 → 字面
};

FallbackCache& fallback_cache()
{
    static FallbackCache c;
    return c;
}

bool typeface_has(const SkTypeface* tf, SkUnichar cp)
{
    return tf && tf->unicharToGlyph(cp) != 0;
}

sk_sp<SkTypeface> family_typeface(const char* family)
{
    auto& c = fallback_cache();
    {
        std::lock_guard<std::mutex> lk(c.mtx);
        auto it = c.by_family.find(family);
        if (it != c.by_family.end()) return it->second;
    }
    const sk_sp<SkFontMgr>& mgr = default_font_mgr();
    sk_sp<SkTypeface> tf = mgr ? mgr->matchFamilyStyle(family, SkFontStyle::Normal()) : nullptr;
    std::lock_guard<std::mutex> lk(c.mtx);
    c.by_family[family] = tf;
    return tf;
}

sk_sp<SkTypeface> pick_covering(SkUnichar cp, const char* const* families, std::size_t count)
{
    for (std::size_t i = 0; i < count; ++i) {
        sk_sp<SkTypeface> tf = family_typeface(families[i]);
        if (typeface_has(tf.get(), cp)) return tf;
    }
    return nullptr;
}

} // namespace

sk_sp<SkTypeface> fallback_typeface_for(const SkTypeface* base, SkUnichar cp)
{
    if (!base || typeface_has(base, cp)) return nullptr;
    auto& c = fallback_cache();
    const std::uint64_t key = (static_cast<std::uint64_t>(base->uniqueID()) << 32) | cp;
    {
        std::lock_guard<std::mutex> lk(c.mtx);
        auto it = c.by_cp.find(key);
        if (it != c.by_cp.end()) return it->second;
    }
    const bool cjk = is_cjk_cp(cp);
    const char* const* first = cjk ? kCjkFamilies : kTypoFamilies;
    const std::size_t first_n = cjk ? std::size(kCjkFamilies) : std::size(kTypoFamilies);
    const char* const* second = cjk ? kTypoFamilies : kCjkFamilies;
    const std::size_t second_n = cjk ? std::size(kTypoFamilies) : std::size(kCjkFamilies);

    sk_sp<SkTypeface> found = pick_covering(cp, first, first_n);
    if (!found) {
        // 系统级字符回退（DWrite/FontConfig 各自实现），命中后再核一次覆盖。
        const sk_sp<SkFontMgr>& mgr = default_font_mgr();
        if (mgr) {
            sk_sp<SkTypeface> tf = mgr->matchFamilyStyleCharacter(
                nullptr, SkFontStyle::Normal(), nullptr, 0, cp);
            if (typeface_has(tf.get(), cp)) found = std::move(tf);
        }
    }
    if (!found) found = pick_covering(cp, second, second_n);

    std::lock_guard<std::mutex> lk(c.mtx);
    c.by_cp[key] = found;
    return found;
}

// CSS 族名链内首个覆盖该码点的字面（链按声明顺序，已在 create_font 去重）。
sk_sp<SkTypeface> chain_covering(const std::vector<sk_sp<SkTypeface>>* chain, SkUnichar cp)
{
    if (!chain) return nullptr;
    for (const sk_sp<SkTypeface>& tf : *chain) {
        if (typeface_has(tf.get(), cp)) return tf;
    }
    return nullptr;
}

std::vector<FontSegment> plan_font_segments(const SkTypeface* base, const char* text,
                                            std::size_t len,
                                            const std::vector<sk_sp<SkTypeface>>* chain)
{
    std::vector<FontSegment> segs;
    if (!base || !text || len == 0) return segs;
    const std::vector<DecodedCp> cps = decode_utf8(text, len);

    std::vector<SkUnichar> uni;
    uni.reserve(cps.size());
    for (const DecodedCp& d : cps) {
        if (d.cp >= 0x80) uni.push_back(d.cp);
    }
    // 纯 ASCII：任何正常字面都覆盖，直接走单字面快路径（零额外开销）。
    if (uni.empty()) return segs;

    std::vector<SkGlyphID> gid(uni.size(), 0);
    base->unicharsToGlyphs(uni.data(), static_cast<int>(uni.size()), gid.data());

    std::size_t ui = 0;
    const SkTypeface* cur_tf = base;
    sk_sp<SkTypeface> cur_hold;      // nullptr = base
    std::uint32_t seg_begin = 0;
    bool used_fallback = false;
    for (std::size_t i = 0; i < cps.size(); ++i) {
        const DecodedCp& d = cps[i];
        const SkTypeface* tf = base;
        sk_sp<SkTypeface> hold;
        if (d.cp >= 0x80) {
            const SkGlyphID g = gid[ui++];
            if (g == 0) {
                // CSS 语义：先按 font-family 列表顺序找覆盖该码点的族，再退系统回退。
                hold = chain_covering(chain, d.cp);
                if (!hold) hold = fallback_typeface_for(base, d.cp);
                if (hold) { tf = hold.get(); used_fallback = true; }
            }
        }
        if (i == 0) { cur_tf = tf; cur_hold = hold; seg_begin = d.begin; continue; }
        if (tf != cur_tf) {
            segs.push_back(FontSegment{ cur_hold, seg_begin, d.begin });
            cur_tf = tf;
            cur_hold = hold;
            seg_begin = d.begin;
        }
    }
    segs.push_back(FontSegment{ cur_hold, seg_begin, static_cast<std::uint32_t>(len) });
    if (!used_fallback) segs.clear();   // base 全覆盖 → 调用方走单字面快路径
    return segs;
}

sk_sp<SkTypeface> cjk_fallback_for(const SkTypeface* tf, const char* text,
                                   const std::vector<sk_sp<SkTypeface>>* chain)
{
    if (!tf || !text || !*text) return nullptr;
    const std::vector<DecodedCp> cps = decode_utf8(text, std::strlen(text));
    for (const DecodedCp& d : cps) {
        if (d.cp < 0x80) continue;
        if (tf->unicharToGlyph(d.cp) == 0) {
            if (auto hit = chain_covering(chain, d.cp)) return hit;
            return fallback_typeface_for(tf, d.cp);
        }
    }
    return nullptr;
}


} // namespace skia_detail

// ------------------------------------------------------------
// SkiaMetrics::Impl —— 私有字体集合 + 文本宽度缓存
// ------------------------------------------------------------
struct SkiaMetrics::Impl
{
    std::vector<sk_sp<SkTypeface>> private_fonts;   // add_private_font_* 登记（先于系统族）
    std::unordered_map<std::string, litehtml::pixel_t> width_cache;
    // 字符级选区用：整串一次 glyph advance 展开。byte_end[k] = 第 k 个 UTF-8 字符的
    // 结束字节；cum[k] = [0, byte_end[k-1]) 的累积 advance，cum[0] = 0。
    struct AdvRun {
        std::vector<std::uint32_t> byte_end;
        std::vector<float>         cum;
    };
    std::unordered_map<std::string, AdvRun> adv_cache;
    std::string default_font_name = "DejaVu Sans";
    // 族名全部未命中时的缓存默认字面（按默认族名解析；matchFamilyStyle(nullptr)
    // 在部分 Skia 后端（DWrite）可能返回 null，故先按名解析，再退系统默认）。
    sk_sp<SkTypeface> default_tf;
    // EPUB @font-face 别名索引（batch31）：family → 字体文件路径；路径 → 已加载
    // typeface 缓存（同一文件只解析一次，create_font 高频调用不至于反复读盘）
    render::FontAliasMap alias;
    std::unordered_map<std::string, sk_sp<SkTypeface>> alias_file_cache;
    // 内存别名通道：family → 内嵌字节；字节对象指针 → 已解析字面缓存
    render::FontMemoryAliasMap alias_memory;
    std::unordered_map<const void*, sk_sp<SkTypeface>> alias_memory_cache;
    // @font-face src 中的 local() 系统族名（CSS 族名 → 系统族名列表，按声明顺序）。
    render::FontLocalAliasMap alias_local;
    // 族名+样式 → 解析结果（含未命中 nullptr）。私有字体/别名表变动时必须清空。
    std::unordered_map<std::string, sk_sp<SkTypeface>> family_cache;
};

SkiaMetrics::SkiaMetrics() : m_impl(std::make_unique<Impl>()) {}
SkiaMetrics::~SkiaMetrics() = default;

void SkiaMetrics::set_font_alias_map(const FontAliasMap* map)
{
    m_impl->alias.clear();
    m_impl->alias_file_cache.clear();
    m_impl->family_cache.clear();
    if (map) m_impl->alias = *map;   // 拷贝（容器换书后重新注入）
}

void SkiaMetrics::set_font_memory_alias_map(const FontMemoryAliasMap* map)
{
    m_impl->alias_memory.clear();
    m_impl->alias_memory_cache.clear();
    m_impl->family_cache.clear();
    if (map) m_impl->alias_memory = *map;
}

void SkiaMetrics::set_font_local_alias_map(const FontLocalAliasMap* map)
{
    m_impl->alias_local.clear();
    m_impl->family_cache.clear();
    if (map) m_impl->alias_local = *map;
}

void SkiaMetrics::clear_private_fonts()
{
    m_impl->private_fonts.clear();
    m_impl->alias.clear();
    m_impl->alias_file_cache.clear();
    m_impl->alias_memory.clear();
    m_impl->alias_memory_cache.clear();
    m_impl->alias_local.clear();
    m_impl->family_cache.clear();
}

litehtml::uint_ptr SkiaMetrics::create_font(const litehtml::font_description& descr,
                                            litehtml::font_metrics* fm)
{
    if (!fm) return 0;
    const float sz = (static_cast<float>(descr.size) > 0.0f)
        ? static_cast<float>(descr.size) : 16.0f;
    const SkFontStyle want = to_sk_style(descr);
    const sk_sp<SkFontMgr>& mgr = default_font_mgr();

    // 1) 字面解析：书内私有字体优先（按族名匹配），否则按系统字体族走 mgr；
    //    仍未命中时查 @font-face 别名索引（batch31：CSS 族名 ≠ 字体内部族名的场景）。
    //    列表首个命中的族作 base，其余命中族按声明顺序进 css_chain（缺字时逐字符
    //    按链回退，符合 CSS font-family 语义）。
    auto resolve_family = [&](const std::string& fam) -> sk_sp<SkTypeface> {
        const std::string cache_key = fam + "|" + std::to_string(want.weight()) + "|" +
                                      std::to_string(static_cast<int>(want.slant()));
        if (auto it = m_impl->family_cache.find(cache_key); it != m_impl->family_cache.end())
            return it->second;
        sk_sp<SkTypeface> found;
        // 数学字面直通：STIXGeneral 族名直接取进程级数学字面（不依赖系统安装/
        // 私有字体登记，el_math 与栅格路径同字面）。
        if (icase_eq(fam.c_str(), "STIXGeneral") || icase_eq(fam.c_str(), "STIX General")) {
            found = skia_detail::math_typeface(want);
        }
        if (!found) {
            for (const sk_sp<SkTypeface>& p : m_impl->private_fonts) {
                SkString name;
                p->getFamilyName(&name);
                if (icase_eq(name.c_str(), fam)) { found = p; break; }
            }
        }
        // 内存别名优先：字节不落盘直接解析；失败再走路径别名。
        if (!found) {
            if (auto mit = m_impl->alias_memory.find(fam); mit != m_impl->alias_memory.end()) {
                for (const auto& bytes : mit->second) {
                    if (!bytes || bytes->empty()) continue;
                    auto& cached = m_impl->alias_memory_cache[bytes.get()];
                    if (!cached) {
                        auto stream = SkMemoryStream::MakeCopy(bytes->data(), bytes->size());
                        if (!stream) continue;
                        cached = mgr ? mgr->makeFromStream(std::move(stream), 0) : nullptr;
                    }
                    if (cached) { found = cached; break; }
                }
            }
        }
        // 显式 @font-face 别名优先于系统匹配：DWrite/Freetype 对未知族名的
        // matchFamilyStyle 常返回非空回退字面，若先系统匹配会提前命中、使别名落空。
        if (!found) {
            if (auto it = m_impl->alias.find(fam); it != m_impl->alias.end()) {
                for (const std::string& path : it->second) {
                    auto& cached = m_impl->alias_file_cache[path];
                    if (!cached) {
                        // 与 add_private_font_file 同口径：文件读入内存走 makeFromStream
                        //（Windows DWrite 后端的 SkFontMgr 不保证支持 makeFromFile）
                        std::ifstream f(path, std::ios::binary);
                        if (!f) continue;
                        std::vector<std::uint8_t> bytes(
                            (std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
                        if (bytes.empty()) continue;
                        auto stream = SkMemoryStream::MakeCopy(bytes.data(), bytes.size());
                        if (!stream) continue;
                        cached = mgr ? mgr->makeFromStream(std::move(stream), 0) : nullptr;
                    }
                    if (cached) { found = cached; break; }
                }
            }
        }
        // @font-face src 的 local() 列表：url() 源全部缺失时按声明顺序匹配系统字体。
        // 须校验解析结果的族名与请求严格相等——DWrite/Freetype 对未安装族名仍会返回
        // 通用回退字面，不校验会把"未安装"误判成命中。
        if (!found && mgr) {
            if (auto lit = m_impl->alias_local.find(fam); lit != m_impl->alias_local.end()) {
                for (const std::string& local_name : lit->second) {
                    if (local_name.empty()) continue;
                    sk_sp<SkTypeface> cand = mgr->matchFamilyStyle(local_name.c_str(), want);
                    if (!cand) continue;
                    SkString got;
                    cand->getFamilyName(&got);
                    if (icase_eq(got.c_str(), local_name)) { found = std::move(cand); break; }
                }
            }
        }
        if (!found && mgr) {
            sk_sp<SkTypeface> cand = mgr->matchFamilyStyle(fam.c_str(), want);
            if (cand && (is_generic_family(fam) || family_name_matches(fam, cand.get())))
                found = std::move(cand);
        }
        m_impl->family_cache.emplace(cache_key, found);   // 缓存含未命中（nullptr）
        return found;
    };

    sk_sp<SkTypeface> tf;
    std::vector<sk_sp<SkTypeface>> chain;
    for (const std::string& fam : split_families(descr.family)) {
        sk_sp<SkTypeface> cand = resolve_family(fam);
        if (!cand) continue;
        if (!tf) { tf = std::move(cand); continue; }
        bool dup = false;
        for (const sk_sp<SkTypeface>& c : chain) {
            if (c && c->uniqueID() == cand->uniqueID()) { dup = true; break; }
        }
        if (!dup && cand->uniqueID() != tf->uniqueID()) chain.push_back(std::move(cand));
    }
    // 2) 族名全部未命中时的兜底：先按缓存默认族名解析并缓存默认字面；
    //    matchFamilyStyle(nullptr) 在部分后端可能返回 null，不能作为唯一兜底。
    if (!tf && mgr) {
        const bool familyLooksCjk = is_cjk_family(descr.family);
        if (familyLooksCjk) {
            for (const char* cjk : {"Noto Sans CJK SC", "Noto Sans CJK",
                                    "WenQuanYi Micro Hei", "WenQuanYi Zen Hei"}) {
                tf = mgr->matchFamilyStyle(cjk, want);
                if (tf) break;
            }
        }
        if (!tf) {
            if (!m_impl->default_tf) {
                m_impl->default_tf = mgr->matchFamilyStyle(m_impl->default_font_name.c_str(), want);
                if (!m_impl->default_tf) m_impl->default_tf = mgr->matchFamilyStyle(nullptr, want);
            }
            tf = m_impl->default_tf;
        }
    }

    // 2) 仿真粗/斜体（batch22 缺口 #4）：字面风格不满足请求时合成
    skia_detail::SkiaFontRec rec;
    rec.typeface = tf;
    rec.size = sz;
    if (tf) {
        const SkFontStyle got = tf->fontStyle();
        rec.faux_bold = (want.weight() >= 600 && got.weight() < 600);
        rec.faux_italic = (want.slant() != SkFontStyle::kUpright_Slant &&
                           got.slant() == SkFontStyle::kUpright_Slant);
    }

    // 3) 度量填充（SkFontMetrics → litehtml font_metrics，正号约定与 D2D/SW 一致）
    SkFont font(tf, sz);
    SkFontMetrics m;
    font.getMetrics(&m);
    fm->font_size = litehtml::pixel_t(sz);
    fm->ascent    = litehtml::pixel_t(-m.fAscent);                 // 基线上方，正
    fm->descent   = litehtml::pixel_t(m.fDescent);                 // 基线下方，正
    fm->height    = litehtml::pixel_t(-m.fAscent + m.fDescent);
    if (static_cast<float>(fm->height) <= 0.0f) fm->height = litehtml::pixel_t(sz * 1.2f);
    fm->x_height  = litehtml::pixel_t(m.fXHeight > 0 ? m.fXHeight : sz * 0.5f);
    fm->ch_width  = litehtml::pixel_t(sz * 0.6f);
    fm->sub_shift = litehtml::pixel_t(sz / 5.0f);
    fm->super_shift = litehtml::pixel_t(sz / 3.0f);
    fm->draw_spaces = true;

    rec.ascent = static_cast<float>(fm->ascent);

    // A2-1：text-decoration 随字体句柄登记（线条绘制在 SkiaRenderTarget::draw_text）。
    rec.decoration_line = descr.decoration_line;
    rec.decoration_style = static_cast<int>(descr.decoration_style);
    rec.decoration_thickness = descr.decoration_thickness.is_predefined()
        ? 0.0f : descr.decoration_thickness.val();
    rec.decoration_color = descr.decoration_color;

    // 阶段16：text-emphasis 随字体句柄登记（着重号绘制在 SkiaRenderTarget::draw_text）。
    rec.emphasis_style = descr.emphasis_style;
    rec.emphasis_color = descr.emphasis_color;
    rec.emphasis_position = descr.emphasis_position;

    // CSS 族链：base 之后的命中族按声明顺序登记，供逐字符回退使用。
    rec.css_chain = std::move(chain);
    rec.chain_id = skia_detail::font_chain_id(rec.css_chain);

    return skia_detail::register_font(std::move(rec));
}

void SkiaMetrics::delete_font(litehtml::uint_ptr hFont)
{
    skia_detail::unregister_font(hFont);
}

litehtml::pixel_t SkiaMetrics::text_width(const char* text, litehtml::uint_ptr hFont)
{
    if (!text || !*text || !hFont) return 0;
    const auto rec = skia_detail::lookup_font(hFont);
    if (!rec) return 0;

    // P2-3：稳定键基于原始 typeface（地址无关、进程内不回收）。分段回退是
    // (typeface,text) 的确定性结果，故无需先算分段即可查缓存——命中直接返回，
    // 未命中才做覆盖分段与 SkFont 构建，避免每次 text_width 都重算 fallback。
    const std::uint32_t tf_id = rec->typeface ? rec->typeface->uniqueID() : 0u;
    const std::string use_key = skia_detail::make_width_cache_key(
        tf_id, rec->size, rec->faux_bold, rec->faux_italic, text, rec->chain_id);
    if (auto it = m_impl->width_cache.find(use_key); it != m_impl->width_cache.end())
        return it->second;

    const std::size_t n = std::strlen(text);
    const std::vector<skia_detail::FontSegment> segs =
        skia_detail::plan_font_segments(rec->typeface.get(), text, n, &rec->css_chain);
    float w = 0.0f;
    if (segs.empty()) {
        SkFont font(rec->typeface, rec->size);
        font.setEdging(SkFont::Edging::kAntiAlias);
        font.setSubpixel(true);
        if (rec->faux_bold) font.setEmbolden(true);
        if (rec->faux_italic) font.setSkewX(kSkiaFauxItalicSkew);
        w = font.measureText(text, n, SkTextEncoding::kUTF8);
    } else {
        for (const skia_detail::FontSegment& seg : segs) {
            SkFont font(seg.typeface ? seg.typeface : rec->typeface, rec->size);
            font.setEdging(SkFont::Edging::kAntiAlias);
            font.setSubpixel(true);
            if (rec->faux_bold) font.setEmbolden(true);
            if (rec->faux_italic) font.setSkewX(kSkiaFauxItalicSkew);
            w += font.measureText(text + seg.begin, seg.end - seg.begin, SkTextEncoding::kUTF8);
        }
    }
    const litehtml::pixel_t pw = litehtml::pixel_t(w);
    if (m_impl->width_cache.size() > 8192) {
        // 分批淘汰（一次丢 1024 条）避免满载后整表清空导致重排反复全量测量。
        for (int ev = 0; ev < 1024 && !m_impl->width_cache.empty(); ++ev)
            m_impl->width_cache.erase(m_impl->width_cache.begin());
    }
    m_impl->width_cache.emplace(use_key, pw);
    return pw;
}

litehtml::pixel_t SkiaMetrics::pt_to_px(float pt) const { return pt * 96.0f / 72.0f; }
litehtml::pixel_t SkiaMetrics::get_default_font_size() const { return litehtml::pixel_t(16.0f); }
const char* SkiaMetrics::get_default_font_name() const { return m_impl->default_font_name.c_str(); }

bool SkiaMetrics::add_private_font_memory(const std::uint8_t* data, std::size_t size)
{
    if (!data || size == 0) return false;
    const sk_sp<SkFontMgr>& mgr = default_font_mgr();
    if (!mgr) return false;
    // mgr->makeFromStream：Linux 走 freetype，Windows 走 DWrite，内存字体与
    // DWriteMetrics 的 InMemoryFontFile 同语义
    auto stream = SkMemoryStream::MakeCopy(data, size);
    if (!stream) return false;
    auto tf = mgr->makeFromStream(std::move(stream), 0);
    if (!tf) return false;
    m_impl->private_fonts.push_back(std::move(tf));
    m_impl->family_cache.clear();
    return true;
}

bool SkiaMetrics::add_private_font_file(const char* utf8_path)
{
    if (!utf8_path || !*utf8_path) return false;
    const sk_sp<SkFontMgr>& mgr = default_font_mgr();
    if (!mgr) return false;
    // UTF-8 路径经 platform 层转原生路径读入内存，再走 makeFromStream
    //（与别名表别名缓存同口径；规避 Windows 窄路径按 ANSI 解释丢字符）。
    std::ifstream f(plat::fs_path_from_utf8(utf8_path), std::ios::binary);
    if (!f) return false;
    std::vector<std::uint8_t> bytes(
        (std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (bytes.empty()) return false;
    auto stream = SkMemoryStream::MakeCopy(bytes.data(), bytes.size());
    if (!stream) return false;
    auto tf = mgr->makeFromStream(std::move(stream), 0);
    if (!tf) return false;
    m_impl->private_fonts.push_back(std::move(tf));
    m_impl->family_cache.clear();
    return true;
}

void SkiaMetrics::reset_font_cache()
{
    // 只清文本宽度缓存；hFont 登记表由元素生命周期经 delete_font→unregister_font
    // 回收。此处绝不能 clear_font_registry()：render 与后续 draw 之间元素仍持有旧句柄，
    // 清空会使 draw_text 查表落空、回落默认字面导致正文不可见（P3b 回归）。
    m_impl->width_cache.clear();
    m_impl->adv_cache.clear();
    m_impl->family_cache.clear();
}

litehtml::pixel_t SkiaMetrics::text_advance_prefix(const char* text, litehtml::uint_ptr hFont,
                                                   std::size_t byte)
{
    if (!text || !*text || !hFont || byte == 0) return 0;
    const auto rec = skia_detail::lookup_font(hFont);
    if (!rec) return 0;
    const std::size_t n = std::strlen(text);
    if (byte >= n) return text_width(text, hFont);
    while (byte > 0 && (static_cast<unsigned char>(text[byte]) & 0xC0) == 0x80) --byte;
    if (byte == 0) return 0;

    const std::uint32_t tf_id = rec->typeface ? rec->typeface->uniqueID() : 0u;
    const std::string key = skia_detail::make_width_cache_key(
        tf_id, rec->size, rec->faux_bold, rec->faux_italic, text, rec->chain_id) + "|adv";

    auto it = m_impl->adv_cache.find(key);
    if (it == m_impl->adv_cache.end()) {
        // 与 text_width / draw_text 同 helper 同分段：整串解析一次覆盖分段，前缀不再
        // 各自选字面（否则前缀测量会与绘制漂移）。
        const std::vector<skia_detail::FontSegment> segs =
            skia_detail::plan_font_segments(rec->typeface.get(), text, n, &rec->css_chain);

        Impl::AdvRun run;
        for (std::size_t i = 0; i < n;) {
            const unsigned char c = static_cast<unsigned char>(text[i]);
            std::size_t len = 1;
            if ((c & 0xE0) == 0xC0) len = 2;
            else if ((c & 0xF0) == 0xE0) len = 3;
            else if ((c & 0xF8) == 0xF0) len = 4;
            i += std::min(len, n - i);
            run.byte_end.push_back(static_cast<std::uint32_t>(i));
        }

        auto make_font = [&](const sk_sp<SkTypeface>& tf) {
            SkFont f(tf ? tf : rec->typeface, rec->size);
            f.setEdging(SkFont::Edging::kAntiAlias);
            f.setSubpixel(true);
            if (rec->faux_bold) f.setEmbolden(true);
            if (rec->faux_italic) f.setSkewX(kSkiaFauxItalicSkew);
            return f;
        };

        float acc = 0.0f;
        bool ok = true;
        run.cum.reserve(run.byte_end.size() + 1);
        run.cum.push_back(0.0f);
        auto append_run = [&](const SkFont& f, const char* s, std::size_t len,
                              std::size_t expect_chars) {
            const int glyph_count = f.countText(s, len, SkTextEncoding::kUTF8);
            if (glyph_count <= 0 || static_cast<std::size_t>(glyph_count) != expect_chars) return false;
            std::vector<SkGlyphID> glyphs(static_cast<std::size_t>(glyph_count));
            f.textToGlyphs(s, len, SkTextEncoding::kUTF8, glyphs.data(), glyph_count);
            std::vector<SkScalar> widths(static_cast<std::size_t>(glyph_count));
            f.getWidths(glyphs.data(), glyph_count, widths.data());
            for (SkScalar w : widths) {
                acc += static_cast<float>(w);
                run.cum.push_back(acc);
            }
            return true;
        };

        if (segs.empty()) {
            ok = append_run(make_font(rec->typeface), text, n, run.byte_end.size());
        } else {
            for (const skia_detail::FontSegment& seg : segs) {
                std::size_t chars = 0;
                for (std::uint32_t b = seg.begin; b < seg.end; ++b) {
                    if ((static_cast<unsigned char>(text[b]) & 0xC0) != 0x80) ++chars;
                }
                if (!append_run(make_font(seg.typeface), text + seg.begin,
                                seg.end - seg.begin, chars)) { ok = false; break; }
            }
        }
        if (!ok) {
            // 字形数与字符数不一致（组合字符等）：回落逐前缀 text_width，不入缓存。
            const std::string prefix(text, byte);
            return text_width(prefix.c_str(), hFont);
        }
        if (m_impl->adv_cache.size() > 2048) {
            for (int ev = 0; ev < 256 && !m_impl->adv_cache.empty(); ++ev)
                m_impl->adv_cache.erase(m_impl->adv_cache.begin());
        }
        it = m_impl->adv_cache.emplace(key, std::move(run)).first;
    }

    // byte 落在字符边界上：找最大的 k 使 byte_end[k] <= byte，取 cum[k+1]。
    const Impl::AdvRun& run = it->second;
    const auto ub = std::upper_bound(run.byte_end.begin(), run.byte_end.end(),
                                     static_cast<std::uint32_t>(byte));
    const std::size_t k = static_cast<std::size_t>(ub - run.byte_end.begin());
    return litehtml::pixel_t(run.cum[k]);
}

std::unique_ptr<IMetrics> create_skia_metrics()
{
    return std::make_unique<SkiaMetrics>();
}

} // namespace render
