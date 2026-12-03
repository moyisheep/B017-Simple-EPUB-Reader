// F12：MRU 列表规则回归（去重前置、容量截断、recent 取前 N）。
#include "../App/MruStore.h"

#include <cstdio>
#include <string>
#include <vector>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

int main()
{
    using namespace mru_store;
    std::vector<std::string> mru;
    push(mru, "a.epub", 3);
    push(mru, "b.epub", 3);
    push(mru, "c.epub", 3);
    CHECK(mru.size() == 3);
    CHECK(mru[0] == "c.epub" && mru[2] == "a.epub");

    // 重复打开 a：去重并提到最前，不增长。
    push(mru, "a.epub", 3);
    CHECK(mru.size() == 3);
    CHECK(mru[0] == "a.epub" && mru[1] == "c.epub" && mru[2] == "b.epub");

    // 超容量截断尾部。
    push(mru, "d.epub", 3);
    CHECK(mru.size() == 3);
    CHECK(mru[0] == "d.epub" && mru[2] == "c.epub");

    // cap=0 不保留；空路径忽略。
    std::vector<std::string> zero;
    push(zero, "x.epub", 0);
    CHECK(zero.empty());
    push(mru, "", 3);
    CHECK(mru.size() == 3);

    // recent 取前 N。
    auto top2 = recent(mru, 2);
    CHECK(top2.size() == 2 && top2[0] == "d.epub" && top2[1] == "a.epub");
    CHECK(recent(mru, 99).size() == 3);
    CHECK(recent(mru, 0).empty());

    if (g_fail == 0) { std::printf("test_mru_store: ALL PASS\n"); return 0; }
    std::printf("test_mru_store: %d FAILURE(S)\n", g_fail);
    return 1;
}
