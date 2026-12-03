// 全书搜索中性引擎回归（A1-1）：多章 / 多书 / 边界（空查询 / 无命中 / 超长章 /
// 取消 / 单章命中上限 / 大小写不敏感）。零第三方依赖，随默认构建编译并由 CTest 驱动。
#define NOMINMAX
#include "../Core/FullBookSearch.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {
int g_fail = 0;
int g_pass = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); ++g_fail; }
    else ++g_pass;
}

// 内存夹具：60 章语料；可向指定章注入指定词（重复 repeat 次）。
class FakeSource : public fbs::IChapterSource {
public:
    int count = 60;
    std::vector<std::string> plain;   // 每章纯文本（空则用默认正文）
    std::vector<std::string> titles;

    FakeSource() {
        plain.assign(count, "alpha beta gamma delta epsilon ");
        titles.assign(count, std::string("Ch ") + std::to_string(count));
    }
    int chapter_count() const override { return count; }
    std::string chapter_title(int i) const override {
        return (i >= 0 && i < count) ? titles[i] : std::string();
    }
    std::string chapter_plain(int i) const override {
        return (i >= 0 && i < count) ? plain[i] : std::string();
    }
};

void inject(FakeSource& s, int idx, const std::string& word, int repeat)
{
    for (int k = 0; k < repeat; ++k) s.plain[idx] += word + " ";
}
}

int main()
{
    // ---- 1. 多章命中：mango 落在 5 章，每章 2 次 ----
    {
        FakeSource src;
        const int hits[5] = {0, 10, 20, 30, 50};
        for (int i : hits) inject(src, i, "mango", 2);

        fbs::Searcher searcher(src);
        searcher.start("mango");
        while (searcher.step(16)) { }  // 分片扫完
        check(searcher.done(), "multi-chapter scan finished");
        check(searcher.scanned() == src.count, "all chapters scanned");
        check(static_cast<int>(searcher.hit_count()) == 10, "total hits = 10");
        check(searcher.hit_chapters() == 5, "hit chapters = 5");

        bool spineOk = true;
        for (const auto& h : searcher.hits()) {
            bool listed = false;
            for (int i : hits) if (h.spine == i) listed = true;
            if (!listed || h.chapter_hits != 2) { listed = false; }
            if (!listed) spineOk = false;
        }
        check(spineOk, "hit spine indices + per-chapter count correct");
        check(!searcher.hits().empty() && !searcher.hits()[0].context.empty(),
              "context excerpt present");
    }

    // ---- 2. 多书隔离：第二个源实例互不串结果 ----
    {
        FakeSource a;
        inject(a, 3, "mango", 1);
        FakeSource b;
        inject(b, 7, "mango", 1);
        fbs::Searcher sa(a), sb(b);
        sa.start("mango"); sb.start("mango");
        while (sa.step(16)) { }
        while (sb.step(16)) { }
        check(sa.hit_chapters() == 1 && sa.hits()[0].spine == 3, "book A hits isolated");
        check(sb.hit_chapters() == 1 && sb.hits()[0].spine == 7, "book B hits isolated");
    }

    // ---- 3. 空查询：无命中，直接完成 ----
    {
        FakeSource src;
        fbs::Searcher s(src);
        s.start("");
        check(s.done(), "empty query done immediately");
        check(s.hit_count() == 0, "empty query no hits");
    }

    // ---- 4. 无命中：扫完全书，0 命中 ----
    {
        FakeSource src;
        fbs::Searcher s(src);
        s.start("zzznotthere");
        while (s.step(16)) { }
        check(s.done() && s.hit_count() == 0, "no-match scans all, zero hits");
    }

    // ---- 5. 超长章：单章字节上限截断，不崩溃 ----
    {
        FakeSource src;
        src.plain[5] = std::string(100000, 'x') + " mango mango";
        fbs::Limits lim;
        lim.max_chapter_bytes = 1000;
        fbs::Searcher s(src, lim);
        s.start("mango");
        while (s.step(16)) { }
        check(s.done(), "oversized chapter scan finished");
        // 截断窗口内不含 mango（mango 在 100000x 之后）→ 该章无命中，边界不崩。
        check(s.hit_count() == 0, "truncated window keeps bounded result");
    }

    // ---- 6. 取消通道：cancel 后步进停止，cancelled 标志在位 ----
    {
        FakeSource src;
        for (int i = 0; i < src.count; ++i) inject(src, i, "mango", 1);
        fbs::Searcher s(src);
        s.start("mango");
        s.step(1);  // 扫第一片
        s.cancel();
        check(s.cancelled(), "cancel flag set");
        check(!s.step(16), "cancelled searcher does not continue");
    }

    // ---- 7. 大小写不敏感 ----
    {
        FakeSource src;
        inject(src, 2, "MANGO", 1);
        fbs::Searcher s(src);
        s.start("mango");
        while (s.step(16)) { }
        check(s.hit_count() == 1, "case-insensitive match");
    }

    // ---- 8. 单章命中上限 ----
    {
        FakeSource src;
        for (int k = 0; k < 20; ++k) src.plain[4] += "mango ";
        fbs::Limits lim;
        lim.max_hits_per_chapter = 3;
        fbs::Searcher s(src, lim);
        s.start("mango");
        while (s.step(16)) { }
        check(static_cast<int>(s.hit_count()) == 3, "per-chapter hit cap enforced");
    }

    if (g_fail) { std::printf("fullbook_search: %d FAILED\n", g_fail); return 1; }
    std::printf("fullbook_search: %d checks passed\n", g_pass);
    return 0;
}
