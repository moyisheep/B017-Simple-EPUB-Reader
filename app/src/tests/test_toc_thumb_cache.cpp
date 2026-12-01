// F15：目录缩略图有界 LRU 缓存回归（容量淘汰/命中提权/组合键）。
#include "toc_thumb_cache.h"

#include <cstdio>
#include <string>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

int main()
{
    using namespace toc_thumb;
    BoundedCache cache(2);
    CHECK(cache.capacity() == 2 && cache.size() == 0);

    Thumb a{2, 2, {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12}};
    Thumb b{1, 1, {9, 9, 9}};
    cache.put("k1", a);
    cache.put("k2", b);
    CHECK(cache.size() == 2);

    Thumb out;
    CHECK(cache.get("k1", out));
    CHECK(out.w == 2 && out.rgb[0] == 1);

    // 访问 k1 后再插入 k3：k2 最久未用被淘汰，k1 保留。
    cache.put("k3", a);
    CHECK(cache.size() == 2);
    CHECK(cache.get("k1", out));
    CHECK(!cache.get("k2", out));
    CHECK(cache.get("k3", out));

    // 覆盖写不增加容量。
    cache.put("k1", b);
    CHECK(cache.size() == 2);
    CHECK(cache.get("k1", out) && out.w == 1);

    // 缩容淘汰。
    cache.set_capacity(1);
    CHECK(cache.size() == 1);
    CHECK(cache.get("k1", out));

    cache.clear();
    CHECK(cache.size() == 0);
    CHECK(!cache.get("k1", out));

    // 组合键区分书与 spine。
    CHECK(make_key("C:/a.epub", 3) == "C:/a.epub#3");
    CHECK(make_key("C:/b.epub", 3) != make_key("C:/a.epub", 3));

    if (g_fail == 0) { std::printf("test_toc_thumb_cache: ALL PASS\n"); return 0; }
    std::printf("test_toc_thumb_cache: %d FAILURE(S)\n", g_fail);
    return 1;
}
