// test_image_oversubscribe.cpp —— 全表超订的安全性（SIMP-26）
//
// 背景：14 类缓存各自申报 cap_share，**合计 1.52 > 1，是故意超订**（数值与论证见
// Platform/CachePolicy.h，本用例直接引用同一份常量，不抄数字——抄错会与被测一起错）。
// 论证的核心是"真正的兜底是跨缓存按字节淘汰，且 floor 合计 0.66 < 1 所以一定收得动"。
// 本用例把这条论证变成断言：让**图片类五个客户与其余九类同时吃满**，总量被推过额度，
// 然后每写一条就检查记账总量。
//
// 三个入口（ctest 各注册一条，额度由 SR_MEM_BUDGET_MB 给）：
//   --pages     全部 14 类吃到各自 cap（每张 4MB 记账，≈常规压缩页/图的量级）：
//               断言**严格** total <= limit、淘汰真的发生、保底额没被越权突破。
//   --degraded  同上但额度 64MB（降级档）：同一不变量在小额度下仍成立。
//   --oversized 每张 22.9MB（2000×3000 RGBA 扫描页）超过 pdf/djvu/html/sdl 的 cap：
//               这是**不变量 I4 的已知松弛**——每条都大于 cap 时缓存被钉在一条上，
//               谁也淘汰不了，断言放宽到文档化上界 limit + Σ(单条 − cap)+，
//               并把实测倍数与 evict==0 一起打出来（不许把它当"总量恒 ≤ 额度"）。
//
// 记账口径：put() 的 bytes 参数就是账上的数字（预算只看它），所以"声称字节"足以
// 驱动被测路径，不必真的分配 22.9MB——被测对象是记账与淘汰，不是分配器。真实分配
// 的那几条用真字符串，确认"真数据走的是同一条路"。
#include "BoundedLruCache.h"
#include "CachePolicy.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

void check_true(const char* what, bool cond, long long actual, long long boundary) {
    ++g_checks;
    if (cond) return;
    ++g_failures;
    std::fprintf(stderr, "FAIL %s: got %lld, boundary %lld\n", what, actual, boundary);
}

void check_eq(const char* what, long long actual, long long expected) {
    ++g_checks;
    if (actual == expected) return;
    ++g_failures;
    std::fprintf(stderr, "FAIL %s: got %lld, want %lld\n", what, actual, expected);
}

constexpr std::size_t kKB = 1024;
constexpr std::size_t kMB = 1024 * 1024;
constexpr std::size_t kScanPage = 2000u * 3000u * 4u;   // 22.9MB RGBA：实测扫描页尺寸

using Cache = mem::BoundedLruCache<std::string, std::string>;

struct Row {
    Cache* cache;
    const char* name;
};

// 13 类走 BoundedLruCache 的缓存，额度全部取自 mem::policy（与生产同一份常量）。
// 顺序即全表顺序（正文 → 图片），便于把失败信息对回报告里的四列表。
struct Fixture {
    Cache epub{"epub-entry", mem::policy::kEpubEntry, 8192};
    Cache shared{"shared-chapter", mem::policy::kSharedChapter, 512};
    Cache chapter{"chapter-text", mem::policy::kChapterText, 4096};
    Cache txt{"txt-html", mem::policy::kTxtHtml, 2048};
    Cache chm_frame{"chm-frame", mem::policy::kChmFrame, 1024};
    Cache chm_topic{"chm-topic", mem::policy::kChmTopic, 1024};
    Cache cbz{"cbz-page", mem::policy::kCbzPage, 256};
    Cache cbr{"cbr-page", mem::policy::kCbrPage, 256};
    Cache pdf_text{"pdf-text", mem::policy::kPdfText, 1024};
    Cache pdf_image{"pdf-image", mem::policy::kPdfImage, 12};
    Cache djvu_image{"djvu-image", mem::policy::kDjvuImage, 16};
    Cache html_image{"html-image", mem::policy::kHtmlImage, 256};
    Cache sdl_image{"sdl-image", mem::policy::kSdlImage, 256};

    std::vector<Row> rows() {
        return { { &epub, "epub-entry" },       { &shared, "shared-chapter" },
                 { &chapter, "chapter-text" },  { &txt, "txt-html" },
                 { &chm_frame, "chm-frame" },   { &chm_topic, "chm-topic" },
                 { &cbz, "cbz-page" },          { &cbr, "cbr-page" },
                 { &pdf_text, "pdf-text" },     { &pdf_image, "pdf-image" },
                 { &djvu_image, "djvu-image" }, { &html_image, "html-image" },
                 { &sdl_image, "sdl-image" } };
    }
};

// portable-img 的模型：申报占用、按自身 cap 自限，但**拒绝**跨线程淘汰
// （PortableContainer::ImageBudgetBridge::cache_trim 恒返回 0，因为绘制路径直接持有
//  map 内 RGBA 地址）。记账语义必须与生产一致，否则测的不是同一件事。
class NonTrimClient final : public mem::BudgetClient {
public:
    NonTrimClient(std::size_t cap, std::size_t floor, std::size_t page)
        : cap_(cap), floor_(floor), page_(page) {
        mem::MemoryBudget::instance().add_client(this);
    }
    ~NonTrimClient() override { mem::MemoryBudget::instance().remove_client(this); }

    // 一次绘制取图：先按自身 cap 淘汰旧图，再计入新图，最后申报（同 img_evict）。
    void add_page() {
        while (bytes_ > 0 && bytes_ + page_ > cap_) {
            bytes_ -= page_;
            ++evicts_;
        }
        bytes_ += page_;
        mem::MemoryBudget::instance().note_insert();
    }
    void fill_to_cap() {
        while (bytes_ + page_ <= cap_) add_page();
    }
    std::uint64_t evicts() const { return evicts_; }
    std::size_t step() const { return page_; }

    const char* cache_name() const override { return "portable-img"; }
    std::size_t cache_bytes() const override { return bytes_; }
    std::size_t cache_cap() const override { return cap_; }
    std::size_t cache_floor() const override { return floor_; }
    std::uint64_t cache_last_use() const override {
        return mem::MemoryBudget::instance().tick();
    }
    std::size_t cache_trim(std::size_t) override { return 0; }   // 拒绝跨线程淘汰
    mem::CacheSnapshot cache_stats() const override {
        mem::CacheSnapshot s;
        s.name = cache_name();
        s.bytes = bytes_;
        s.cap = cap_;
        s.floor = floor_;
        s.evicts = evicts_;
        return s;
    }

private:
    std::size_t cap_ = 0;
    std::size_t floor_ = 0;
    std::size_t page_ = 0;
    std::size_t bytes_ = 0;
    std::uint64_t evicts_ = 0;
};

std::size_t portable_cap(std::size_t limit) {
    return static_cast<std::size_t>(double(limit) * mem::policy::kPortableImage.cap_share);
}
std::size_t portable_floor(std::size_t limit) {
    return static_cast<std::size_t>(double(limit) * mem::policy::kPortableImage.floor_share);
}

// 把 14 类同时吃到各自 cap：轮转写入（谁都不是一次吃满），每写一条检查记账总量。
// 全程不越权淘汰 portable-img（它只靠自身 cap 收缩）。
struct FillResult {
    int writes = 0;
    int violations = 0;
    std::size_t peak = 0;
};

// 每个缓存按自己的 cap 取写入粒度：额度小（64MB 降级档）时各类 cap 只有 4–10MB，
// 用固定 4MB 粒度过不了 cap 就会一条都写不进去，"没超所以没淘汰"变成假绿。
std::size_t chunk_for(std::size_t cap) {
    const std::size_t by_quarter = cap / 4;
    if (by_quarter < 256 * kKB) return 256 * kKB;
    if (by_quarter > 4 * kMB) return 4 * kMB;
    return by_quarter;
}

FillResult fill_all(Fixture& f, NonTrimClient& portable, std::size_t limit) {
    FillResult r;
    std::vector<Row> rows = f.rows();
    for (int round = 0; round < 400; ++round) {
        portable.add_page();
        ++r.writes;
        bool all_full = portable.cache_bytes() + portable.step() > portable.cache_cap();
        for (Row& row : rows) {
            const std::size_t chunk = chunk_for(row.cache->cache_cap());
            if (row.cache->bytes() + chunk <= row.cache->cache_cap()) {
                row.cache->put(std::string(row.name) + "#" + std::to_string(round),
                               std::string(chunk, 'x'), chunk);
                ++r.writes;
                all_full = false;
            }
            const std::size_t total = mem::MemoryBudget::instance().total_bytes();
            if (total > limit) ++r.violations;
            if (total > r.peak) r.peak = total;
        }
        if (all_full) break;
    }
    return r;
}

// 常规尺寸：全部 14 类同时吃满 → 总量被推过额度 → 严格断言回落到额度以内。
int run_pages() {
    mem::MemoryBudget& budget = mem::MemoryBudget::instance();
    const std::size_t limit = budget.limit();
    check_eq("budget.enabled", budget.enabled(), true);
    check_true("limit > 0", limit > 0, (long long)limit, 1);

    // 超订是显式记录下来的：cap 合计 > 1，且 floor 合计 < 1（这正是"一定收得动"）。
    check_true("cap_share sum > 1 (oversubscribed by design)",
               mem::policy::kCapShareSum > 1.0,
               (long long)(mem::policy::kCapShareSum * 1000), 1000);
    check_true("floor_share sum < 1 (trim can always reach the limit)",
               mem::policy::kFloorShareSum < 1.0,
               (long long)(mem::policy::kFloorShareSum * 1000), 1000);

    Fixture f;
    NonTrimClient portable(portable_cap(limit), portable_floor(limit),
                           chunk_for(portable_cap(limit)));
    const FillResult r = fill_all(f, portable, limit);

    // ① 严格不变量：任何一条写入之后记账总量都不得越过额度
    check_eq("no write left total above limit", r.violations, 0);
    check_true("peak <= limit", r.peak <= limit, (long long)r.peak, (long long)limit);
    check_true("total at rest <= limit", budget.total_bytes() <= limit,
               (long long)budget.total_bytes(), (long long)limit);

    // ② 被测条件真的成立：总量曾经接近/达到额度（否则等于什么都没测）
    check_true("pressure was real (peak > 80% of limit)",
               r.peak > limit - limit / 5, (long long)r.peak, (long long)limit);

    // ③ 淘汰确实发生：图片类里至少一类被跨缓存削过
    std::uint64_t evict_total = 0;
    for (Row& row : f.rows()) evict_total += row.cache->cache_stats().evicts;
    check_true("evictions happened (evict > 0)", evict_total > 0,
               (long long)evict_total, 1);
    check_true("portable-img self-capped (evict > 0)", portable.evicts() > 0,
               (long long)portable.evicts(), 1);

    // ④ 拒绝跨线程淘汰的客户不被越权搬走，且它与被保护缓存的占用之和仍容得下
    check_true("portable-img kept its bytes (trim refused)", portable.cache_bytes() > 0,
               (long long)portable.cache_bytes(), 1);
    check_true("portable-img within its own cap",
               portable.cache_bytes() <= portable.cache_cap(),
               (long long)portable.cache_bytes(), (long long)portable.cache_cap());

    // ⑤ 正文类没被图片挤空。口径：floor 是"不得再往下淘汰"的界线，淘汰按整条进行，
    //    所以实际占用最多落到界线以下**一条**——断言要带这一条的余量，否则会把
    //    "刚好差一条"判成违约（第一版就是这样假红：12.0MB vs 12.8MB）。
    check_true("epub-entry within one entry of floor",
               f.epub.bytes() + chunk_for(f.epub.cache_cap()) >= f.epub.cache_floor(),
               (long long)f.epub.bytes(), (long long)f.epub.cache_floor());
    check_true("chapter-text within one entry of floor",
               f.chapter.bytes() + chunk_for(f.chapter.cache_cap()) >= f.chapter.cache_floor(),
               (long long)f.chapter.bytes(), (long long)f.chapter.cache_floor());
    check_true("epub-entry not squeezed to zero", f.epub.bytes() > 0,
               (long long)f.epub.bytes(), 1);

    // ⑥ 单类不越自己的 cap（大图不能靠挤别人多吃）
    for (Row& row : f.rows()) {
        check_true((std::string("within own cap: ") + row.name).c_str(),
                   row.cache->bytes() <= row.cache->cache_cap(),
                   (long long)row.cache->bytes(), (long long)row.cache->cache_cap());
    }

    std::fprintf(stderr,
                 "[oversubscribe] mode=pages limit=%.1fMB writes=%d peak=%.1fMB (%.2fx) "
                 "caps_sum=%.2fx floors_sum=%.2fx evict_total=%llu evict(portable)=%llu\n",
                 double(limit) / double(kMB), r.writes, double(r.peak) / double(kMB),
                 double(r.peak) / double(limit), mem::policy::kCapShareSum,
                 mem::policy::kFloorShareSum, (unsigned long long)evict_total,
                 (unsigned long long)portable.evicts());
    return g_failures;
}

// 超大单条：22.9MB 大于 pdf/djvu/html/sdl 在 64MB 额度下的 cap。
// 图片类 keep_last=false（调用方持 shared_ptr，淘汰只导致重解），因此**每条写入后
// 总量仍必须 <= 额度**，缓存可以一枚都不留。
// 改前（keep_last 对图片类也为 true）实测 total=140.0MB = 2.19 倍额度——本用例就是
// 那条越界的回归锁。
int run_oversized() {
    mem::MemoryBudget& budget = mem::MemoryBudget::instance();
    const std::size_t limit = budget.limit();

    Fixture f;
    NonTrimClient portable(portable_cap(limit), portable_floor(limit), kScanPage);

    // 正文类保持 keep_last=true：它们按最低保障额占位，且单条不会大于 22.9MB。
    std::vector<Row> text_rows = { { &f.epub, "epub-entry" },       { &f.shared, "shared-chapter" },
                                   { &f.chapter, "chapter-text" },  { &f.txt, "txt-html" },
                                   { &f.chm_frame, "chm-frame" },   { &f.chm_topic, "chm-topic" },
                                   { &f.cbz, "cbz-page" },          { &f.cbr, "cbr-page" },
                                   { &f.pdf_text, "pdf-text" } };
    for (Row& row : text_rows) {
        const std::size_t want = row.cache->cache_floor();
        const std::size_t chunk = 256 * kKB;
        for (std::size_t done = 0; done < want; done += chunk) {
            const std::size_t n = std::min(chunk, want - done);
            row.cache->put(std::string(row.name) + "@" + std::to_string(done),
                           std::string(n, 'x'), n);
        }
    }

    std::vector<Row> image_rows = { { &f.pdf_image, "pdf-image" },   { &f.djvu_image, "djvu-image" },
                                    { &f.html_image, "html-image" }, { &f.sdl_image, "sdl-image" } };

    // 每写一条就查一次总量：这是 keep_last=false 换来的硬不变量。
    int violations = 0;
    std::size_t peak = 0;
    for (int round = 0; round < 3; ++round) {
        portable.add_page();
        for (Row& row : image_rows) {
            row.cache->put(std::string(row.name) + "#" + std::to_string(round),
                           std::string(1, 'x'), kScanPage);
            const std::size_t total = mem::MemoryBudget::instance().total_bytes();
            if (total > limit) ++violations;
            if (total > peak) peak = total;
        }
    }

    const std::size_t total = budget.total_bytes();
    std::uint64_t evicts = 0;
    std::size_t pinned = 0;
    for (Row& row : image_rows) {
        evicts += row.cache->cache_stats().evicts;
        if (row.cache->bytes() > row.cache->cache_cap()) ++pinned;
    }

    check_eq("no write left total above limit", violations, 0);
    check_true("peak <= limit", peak <= limit, (long long)peak, (long long)limit);
    check_true("total at rest <= limit", total <= limit,
               (long long)total, (long long)limit);
    // 单条超过 cap 时必须真的被淘汰掉，不许钉在缓存里把总量顶过额度。
    check_eq("no cache pinned above its own cap", (long long)pinned, 0);
    check_true("oversized entries evicted", evicts > 0, (long long)evicts, 1);
    for (Row& row : image_rows) {
        check_true((std::string("fits own cap: ") + row.name).c_str(),
                   row.cache->bytes() <= row.cache->cache_cap(),
                   (long long)row.cache->bytes(), (long long)row.cache->cache_cap());
    }

    std::fprintf(stderr,
                 "[oversubscribe] mode=oversized limit=%.1fMB total=%.1fMB (%.2fx) "
                 "peak=%.1fMB evict=%llu page=%.1fMB  (keep_last=true 时实测 140.0MB / 2.19x)\n",
                 double(limit) / double(kMB), double(total) / double(kMB),
                 double(total) / double(limit), double(peak) / double(kMB),
                 (unsigned long long)evicts, double(kScanPage) / double(kMB));
    return g_failures;
}

}  // namespace

int main(int argc, char** argv) {
    const char* mode = (argc > 1) ? argv[1] : "--pages";
    int failures = 0;
    if (std::strcmp(mode, "--oversized") == 0) {
        failures = run_oversized();
    } else {
        failures = run_pages();
    }
    const std::size_t left = mem::MemoryBudget::instance().total_bytes();
    if (left != 0) {
        ++failures;
        std::fprintf(stderr, "FAIL caches unregistered at exit: %llu bytes\n",
                     (unsigned long long)left);
    }
    std::fprintf(stderr, "[image_oversubscribe] mode=%s checks=%d failures=%d\n",
                 mode, g_checks, failures);
    return failures == 0 ? 0 : 1;
}
