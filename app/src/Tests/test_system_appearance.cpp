// F7：系统深浅色只读探测冒烟（Windows 读注册表；非 Windows 返回 Unknown）。
// 不写注册表；仅校验返回枚举合法且 is_dark 与 detect 一致。
#include "../Theme/SystemAppearance.h"

#include <cstdio>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

int main()
{
    using namespace system_appearance;
    const Mode m = detect();
    CHECK(m == Mode::Unknown || m == Mode::Light || m == Mode::Dark);
    CHECK(is_dark() == (m == Mode::Dark));
    if (g_fail == 0) { std::printf("test_system_appearance: ALL PASS (mode=%d)\n",
                                   static_cast<int>(m)); return 0; }
    std::printf("test_system_appearance: %d FAILURE(S)\n", g_fail);
    return 1;
}
