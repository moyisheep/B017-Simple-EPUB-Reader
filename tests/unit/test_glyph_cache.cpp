// ============================================================
// test_glyph_cache.cpp —— 字形位图缓存：字节上界 + LRU + 面身份
//
// 锁住的四条语义（每条都有反向用例，见下方 PASS 行）：
//   1. **两种面、同一个字形 id → 必须取到不同位图**。这条防的是「键里只有字形 id
//      或只有 FT_Face 指针」：指针会被复用（release_all / 克隆池淘汰后重新分配到
//      同一地址），指针相等不等于同一个面。现在的键是「面登记序号 + 面代际 + 字形 +
//      字号 + 栅格化标志」。
//   2. **跨字号不串**：同一字形在两个字号下各自缓存，重复取回同一字号必须逐字节相同。
//   3. **淘汰后重取逐字节相同**：clear（等价于全部被淘汰）后重新栅格化，结果必须与
//      第一次逐字节一致——证明缓存只是加速，不改内容。
//   4. **上界真的生效**：字形缓存挂自身上界（kGlyph），溢出时按 LRU 淘汰，占用不得
//      越过上界；且它**不进**全进程内存预算（budgeted=false），
//      MemoryBudget::snapshot() 里不得出现 sdl-glyph。
// 另有一条边界用例：上界为 0 时不崩（BoundedLruCache 层，keep_last=false）。
// ============================================================
#include "../Render/SdlFont.h"
#include "../Platform/BoundedLruCache.h"
#include "../Platform/CachePolicy.h"
#include "../Platform/MemoryBudget.h"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#ifndef SR_TESTDATA_DIR
#define SR_TESTDATA_DIR "data"
#endif

namespace sd = render::sdl_detail;

static int g_fail = 0;

static void check(bool ok, const char* what)
{
    if (ok) std::printf("[PASS] %s\n", what);
    else { std::printf("[FAIL] %s\n", what); ++g_fail; }
}

static std::vector<std::uint8_t> read_file(const std::string& path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) return {};
    return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(f)),
                                     std::istreambuf_iterator<char>());
}

// 位图内容指纹：只在「两份都非空」的前提下比较，避免空对空恒等（CREW：禁止空断言）。
static std::uint64_t bitmap_hash(const sd::CachedGlyph& g)
{
    std::uint64_t h = 1469598103934665603ull;
    for (std::uint8_t b : g.bitmap) { h ^= b; h *= 1099511628211ull; }
    h ^= static_cast<std::uint64_t>(g.width) * 1315423911ull;
    h ^= static_cast<std::uint64_t>(g.rows) * 2654435761ull;
    return h;
}

static bool same_bitmap(const sd::CachedGlyph& a, const sd::CachedGlyph& b)
{
    return a.width == b.width && a.rows == b.rows && a.bitmap == b.bitmap;
}

static bool has_ink(const sd::CachedGlyph& g)
{
    // 非平凡判据：位图里必须有非零覆盖，否则「两份相等/不相等」什么都没证明。
    for (std::uint8_t b : g.bitmap) if (b != 0) return true;
    return false;
}

int main(int argc, char** argv)
{
    // 诊断类输出不缓冲：本用例会刻意跑病态输入，崩溃时未 flush 的行就是全部线索。
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const std::string data_dir = argc > 1 ? argv[1] : SR_TESTDATA_DIR;
    const auto regular = read_file(data_dir + "/fonts/STIXGeneral-Regular.otf");
    const auto bold = read_file(data_dir + "/fonts/STIXGeneral-Bold.otf");
    check(!regular.empty() && !bold.empty(), "两个测试字体可读取（data/fonts/STIXGeneral-*.otf）");
    if (regular.empty() || bold.empty()) {
        std::printf("test_glyph_cache: 1 FAILED（缺字体样本）\n");
        return 1;
    }

    auto bytes_of = [](const std::vector<std::uint8_t>& v) {
        return std::make_shared<const std::vector<std::uint8_t>>(v);
    };
    sd::FontLibrary& lib = sd::font_library();
    FT_Face face_regular = lib.memory_face(bytes_of(regular));
    FT_Face face_bold = lib.memory_face(bytes_of(bold));
    check(face_regular && face_bold, "两个字面建立成功");
    if (!face_regular || !face_bold) {
        std::printf("test_glyph_cache: 1 FAILED（字面建立失败）\n");
        return 1;
    }
    check(face_regular != face_bold, "两个字面是不同的 FT_Face 实例");

    const FT_UInt glyph = FT_Get_Char_Index(face_regular, 'H');
    check(glyph != 0, "字符 'H' 在常规字面里有字形（非 0 索引）");

    // ---- 用例 1：两种面 + 同一字形 id → 不同位图 ----
    const float px = 32.0f;
    auto cg_regular = sd::get_glyph(face_regular, glyph, px);
    auto cg_bold = sd::get_glyph(face_bold, glyph, px);
    check(cg_regular && cg_bold, "两种面都取到字形");
    if (cg_regular && cg_bold) {
        check(cg_regular->valid && cg_bold->valid, "两种面的位图都有效");
        check(has_ink(*cg_regular) && has_ink(*cg_bold), "两边的位图都有非零墨迹（非平凡）");
        check(cg_regular.get() != cg_bold.get(), "两种面得到的是两个不同的缓存条目");
        check(!same_bitmap(*cg_regular, *cg_bold),
              "同一字形 id 在常规面与粗体面上取到**不同**位图（面身份进键）");
        if (same_bitmap(*cg_regular, *cg_bold))
            std::printf("       dims=%dx%d\n", cg_regular->width, cg_regular->rows);
    }

    // ---- 用例 2：跨字号不串，且同字号重复取回逐字节相同 ----
    auto cg_small_a = sd::get_glyph(face_regular, glyph, 16.0f);
    auto cg_large = sd::get_glyph(face_regular, glyph, 48.0f);
    auto cg_small_b = sd::get_glyph(face_regular, glyph, 16.0f);
    check(cg_small_a && cg_large && cg_small_b, "三个字号/两次取回都拿到结果");
    if (cg_small_a && cg_large && cg_small_b) {
        check(cg_small_a->rows < cg_large->rows, "48px 的位图比 16px 高（字号真的起作用）");
        check(same_bitmap(*cg_small_a, *cg_large) == false, "16px 与 48px 的位图不同（跨字号不串）");
        check(same_bitmap(*cg_small_a, *cg_small_b), "第二次取 16px 与第一次逐字节相同（命中不改内容）");
    }

    // ---- 用例 3：清空后重取逐字节相同 ----
    const std::uint64_t before_hash = cg_small_a ? bitmap_hash(*cg_small_a) : 0;
    sd::clear_glyph_cache();
    auto cg_after_clear = sd::get_glyph(face_regular, glyph, 16.0f);
    check(cg_after_clear && cg_after_clear->valid, "清空缓存后重新取到有效位图");
    if (cg_after_clear && cg_small_a) {
        check(bitmap_hash(*cg_after_clear) == before_hash,
              "淘汰/清空后重取的位图与首次逐字节相同（指纹相等）");
    }

    // ---- 用例 4：字形缓存不进总预算 ----
    {
        std::vector<mem::CacheSnapshot> snap;
        mem::MemoryBudget::instance().snapshot(snap);
        bool found = false;
        for (const auto& s : snap) if (s.name && std::string(s.name) == "sdl-glyph") found = true;
        check(!found, "字形缓存不出现在统一内存预算的客户端表里（budgeted=false）");
    }
    {
        const mem::CacheSnapshot gs = sd::glyph_cache_snapshot();
        check(std::string(gs.name ? gs.name : "") == "sdl-glyph", "统计行的客户端名仍是 sdl-glyph");
        check(gs.cap == mem::policy::kGlyph.legacy_bytes,
              "字形缓存的上界等于 kGlyph.legacy_bytes（挂自身上界，不随总额度缩放）");
        check(gs.bytes > 0, "缓存占用非零（确实存了东西）");
    }

    // ---- 用例 5：上界真的生效（LRU 淘汰，占用不越过上界） ----
    {
        // 260px 下 STIX 单字形位图约 12KB；撑到 12MB 上界需要上千个字形，
        // 所以扫到 U+3000（实测这一段的映射字形数 ~1200+）。
        sd::clear_glyph_cache();
        int loaded = 0;
        for (std::uint32_t cp = 0x20; cp < 0x3000 && loaded < 4000; ++cp) {
            const FT_UInt gi = FT_Get_Char_Index(face_regular, cp);
            if (gi == 0) continue;
            (void)sd::get_glyph(face_regular, gi, 260.0f);
            ++loaded;
        }
        const mem::CacheSnapshot gs = sd::glyph_cache_snapshot();
        std::printf("[INFO] 载入 %d 个 200px 字形后 bytes=%zu cap=%zu evicts=%llu\n", loaded,
                    gs.bytes, gs.cap, static_cast<unsigned long long>(gs.evicts));
        check(loaded > 200, "确实载入了足够多的字形（用例非空）");
        check(gs.evicts > 0, "发生淘汰（上界真的生效）");
        check(gs.bytes <= gs.cap, "占用未越过自身上界");
    }

    // ---- 用例 6（边界）：上界为 0 时不崩 ----
    {
        mem::BoundedLruCache<int, int> zero("test-zero-cap", mem::CacheBudget{ 0, 0.0, 0.0, false, true });
        for (int i = 0; i < 8; ++i) zero.put(i, i * 10, 1024);
        int v = -1;
        check(zero.bytes() == 0 && zero.size() == 0, "上界 0：插入立即淘汰，占用恒为 0");
        check(zero.get(0, v) == false, "上界 0：取不到任何条目（不崩）");
        check(zero.cache_stats().cap == 0, "上界 0：统计里的 cap 如实为 0");
    }

    // ---- 用例 7（反向）：未进预算的缓存不触发跨缓存淘汰 ----
    {
        // budgeted=false 的缓存即使塞满，也不该让注册进预算的缓存被裁。
        mem::BoundedLruCache<int, int> guarded("test-budgeted", mem::CacheBudget{ 1 << 20, 0.0, 0.0, true, true });
        mem::BoundedLruCache<int, int> free_one("test-unbudgeted", mem::CacheBudget{ 1 << 20, 0.0, 0.0, false, false });
        for (int i = 0; i < 512; ++i) guarded.put(i, i, 1024);   // 0.5MB
        const std::size_t before = guarded.bytes();
        for (int i = 0; i < 4096; ++i) free_one.put(i, i, 1024);  // 4MB，远超 1MB 自身上界
        std::printf("[INFO] budgeted bytes=%zu -> %zu；unbudgeted bytes=%zu\n", before,
                    guarded.bytes(), free_one.bytes());
        check(free_one.bytes() <= (1u << 20), "未进预算的缓存仍被自身上界管住");
        check(guarded.bytes() == before, "未进预算的缓存的增长没有把别的缓存挤掉");
    }

    std::printf("TEST_GLYPH_CACHE: %s (failures=%d)\n", g_fail == 0 ? "ALL PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
