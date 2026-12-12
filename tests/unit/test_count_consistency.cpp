// G12：计数一致性回归。
//  A. P2-4 遍历计数中性 TU（navcount）：复位 / 单调递增 / 并发累加无丢失。
//  B. 全书搜索中性引擎（fbs::Searcher）：命中总数 == 列表条数、命中章数 == 去重
//     spine 数、章内 chapter_hits 与实际出现次数相符、重复扫描确定性一致、
//     重启查询清空旧结果、完成后步进不重复累计。
#define NOMINMAX
#include "../Core/FullBookSearch.h"
#include "../App/NavSelectionCount.h"

#include <cstdio>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

namespace {
int g_fail = 0;
int g_pass = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); ++g_fail; }
    else ++g_pass;
}

// 内存夹具：每章纯文本由用例注入。
class FakeSource : public fbs::IChapterSource {
public:
    std::vector<std::string> plain;
    std::vector<std::string> titles;
    int chapter_count() const override { return static_cast<int>(plain.size()); }
    std::string chapter_title(int i) const override {
        return (i >= 0 && i < chapter_count()) ? titles[i] : std::string();
    }
    std::string chapter_plain(int i) const override {
        return (i >= 0 && i < chapter_count()) ? plain[i] : std::string();
    }
};

// 非重叠小写出现次数（与引擎大小写不敏感口径对照用）。
int count_occurrences(const std::string& text, const std::string& q)
{
    if (q.empty()) return 0;
    int n = 0;
    std::size_t pos = 0;
    while ((pos = text.find(q, pos)) != std::string::npos) { ++n; pos += q.size(); }
    return n;
}
}

int main()
{
    // ---- A. P2-4 遍历计数中性 TU ----
    {
        navcount::reset_find_calls();
        check(navcount::find_calls_count() == 0, "counter reset to zero");
        for (int i = 0; i < 5; ++i) navcount::inc_find_calls();
        check(navcount::find_calls_count() == 5, "five increments counted");
        const std::uint64_t after = navcount::find_calls_count();
        navcount::inc_find_calls();
        check(navcount::find_calls_count() >= after, "counter monotonic non-decrease");

        static constexpr int kThreads = 4, kPer = 100;
        std::vector<std::thread> pool;
        for (int t = 0; t < kThreads; ++t)
            pool.emplace_back([]() {
                for (int i = 0; i < kPer; ++i) navcount::inc_find_calls();
            });
        for (auto& th : pool) th.join();
        check(navcount::find_calls_count() == after + 1 + kThreads * kPer,
              "concurrent increments not lost");
        navcount::reset_find_calls();
    }

    // ---- B. 全书搜索命中计数一致性 ----
    {
        // 各章 mango 出现次数：ch0=3, ch1=1, ch2=0, ch3=2, ch4=1（合计 7，4 章）。
        const int expect[5] = {3, 1, 0, 2, 1};
        FakeSource src;
        for (int i = 0; i < 5; ++i) {
            std::string text = "alpha beta gamma ";
            for (int k = 0; k < expect[i]; ++k) text += "mango ";
            src.plain.push_back(text);
            src.titles.push_back("Ch " + std::to_string(i));
        }

        fbs::Searcher s(src);
        s.start("mango");
        while (s.step(16)) { }
        check(s.done(), "scan finished");
        check(static_cast<int>(s.hit_count()) == 7, "total hits == 7");
        check(s.hits().size() == s.hit_count(), "hit_count == hits().size()");
        check(s.hit_chapters() == 4, "hit chapters == 4 distinct spines");

        // 章内计数与实际出现次数相符；spine 归属正确。
        bool perChapterOk = true;
        for (const auto& h : s.hits()) {
            if (h.spine < 0 || h.spine >= 5) { perChapterOk = false; break; }
            if (h.chapter_hits != expect[h.spine]) { perChapterOk = false; break; }
            if (count_occurrences(src.plain[h.spine], "mango") != expect[h.spine])
                perChapterOk = false;
        }
        check(perChapterOk, "per-chapter chapter_hits match actual occurrences");

        // 确定性：同书同词第二次扫描计数一致。
        fbs::Searcher s2(src);
        s2.start("mango");
        while (s2.step(16)) { }
        check(s2.hit_count() == s.hit_count(), "repeat scan deterministic count");

        // 完成后再步进不重复累计。
        const std::size_t before = s.hit_count();
        s.step(16);
        check(s.hit_count() == before, "step after done does not double count");

        // 重启查询：旧结果清空，无命中词计数为 0。
        s.start("zzznotthere");
        check(s.hit_count() == 0 && s.hits().empty(), "restart clears previous hits");
    }

    if (g_fail) { std::printf("count_consistency: %d FAILED\n", g_fail); return 1; }
    std::printf("count_consistency: %d checks passed\n", g_pass);
    return 0;
}
