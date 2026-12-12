// 主题变更通知中心回归（纯内存，无 wx / 平台依赖）。
#include "../App/ThemeManager.h"

#include <cstdio>
#include <vector>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

int main()
{
    theme_mgr::reset();
    CHECK(theme_mgr::observer_count() == 0);

    // 订阅两个观察者，notify 应按注册顺序依次调用。
    std::vector<int> order;
    int idA = theme_mgr::subscribe([&] { order.push_back(1); });
    int idB = theme_mgr::subscribe([&] { order.push_back(2); });
    CHECK(idA > 0 && idB > 0 && idA != idB);
    CHECK(theme_mgr::observer_count() == 2);
    theme_mgr::notify();
    CHECK(order.size() == 2 && order[0] == 1 && order[1] == 2);

    // 退订 A 后仅剩 B。
    theme_mgr::unsubscribe(idA);
    CHECK(theme_mgr::observer_count() == 1);
    order.clear();
    theme_mgr::notify();
    CHECK(order.size() == 1 && order[0] == 2);

    // 无效句柄退订安全。
    theme_mgr::unsubscribe(idA);
    theme_mgr::unsubscribe(-123);
    CHECK(theme_mgr::observer_count() == 1);

    // 重入：观察者在本轮 notify 内新订阅者不在本轮触发，但下一轮触发。
    theme_mgr::reset();
    bool lateCalled = false;
    int lateId = -1;
    theme_mgr::subscribe([&] { lateId = theme_mgr::subscribe([&] { lateCalled = true; }); });
    theme_mgr::notify();
    CHECK(lateId > 0);
    CHECK(!lateCalled);                       // 本轮未触发
    CHECK(theme_mgr::observer_count() == 2);  // 但已登记
    theme_mgr::notify();
    CHECK(lateCalled);                        // 下一轮触发

    // 重入退订：观察者在 notify 内退订自身，下一轮数量减一且不崩溃。
    theme_mgr::reset();
    int selfId = -1;
    int hits = 0;
    selfId = theme_mgr::subscribe([&] { ++hits; theme_mgr::unsubscribe(selfId); });
    theme_mgr::notify();
    CHECK(hits == 1);
    CHECK(theme_mgr::observer_count() == 0);
    theme_mgr::notify();
    CHECK(hits == 1);   // 已退订，不再触发

    // reset 清空。
    theme_mgr::subscribe([&] { ++hits; });
    theme_mgr::reset();
    CHECK(theme_mgr::observer_count() == 0);

    if (g_fail == 0) { std::printf("test_theme_manager: ALL PASS\n"); return 0; }
    std::printf("test_theme_manager: %d FAILURE(S)\n", g_fail);
    return 1;
}
