// SIMP-123：界面（UI）字体设置守护（平台层 + widget 文本解析；不依赖窗口系统）。
//   1) 平台默认：Windows = Microsoft YaHei UI；其它平台空串（沿用系统默认）。
//   2) 候选链：设置值 → 平台默认 → 回退链；空设置时首项为平台默认。
//   3) 族解析：候选里不存在的族被跳过（回退链真的生效），全不存在返回空串。
//   4) widget 默认字体（face 为空）实际命中的字面 = 解析出的族，改设置后跟着变。
#include "../Platform/Platform.h"
#include "../Platform/FreeTypeFaceApi.h"
#include "../Widgets/Widgets.h"

#include <cstdio>
#include <string>
#include <vector>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

static bool has_family(const std::vector<std::string>& v, const std::string& fam)
{
    for (const std::string& f : v)
        if (f == fam) return true;
    return false;
}

int main()
{
    const std::string def = plat::ui_font_default();
#if defined(_WIN32)
    CHECK(def == "Microsoft YaHei UI");
#else
    CHECK(def.empty());
#endif

    // 空设置 = 自动：候选链首项 = 平台默认，且带上回退链。
    plat::set_ui_font_setting(std::string());
    const std::vector<std::string> chain0 = plat::ui_font_candidates();
    if (!def.empty()) {
        CHECK(!chain0.empty() && chain0[0] == def);
        CHECK(has_family(chain0, "Microsoft YaHei"));
        CHECK(has_family(chain0, "Segoe UI"));
    }

    // 设置值优先于平台默认（平台默认仍留在链里兜底）。
    plat::set_ui_font_setting("Segoe UI");
    CHECK(plat::ui_font_setting() == "Segoe UI");
    const std::vector<std::string> chain1 = plat::ui_font_candidates();
    CHECK(!chain1.empty() && chain1[0] == "Segoe UI");
    if (!def.empty()) CHECK(has_family(chain1, def));

    // 族解析：不存在的族被跳过，取第一个真装了的族；全不存在 → 空串。
    const std::string r =
        ftface::resolve_system_family({ "SR No Such Family 9f3a", "Segoe UI" }, false, false);
    std::printf("[ui_font] resolve fallback -> [%s]\n", r.c_str());
    CHECK(r == "Segoe UI");
    const std::string none =
        ftface::resolve_system_family({ "SR No Such Family 9f3a" }, false, false);
    CHECK(none.empty());

    // widget 默认字体（face 为空）= 界面字体：改设置立即换命中的字面。
    widgets::Font f;
    f.px = 14;
    plat::set_ui_font_setting(std::string());
    const std::string autoFace = widgets::resolved_family(f);
    std::printf("[ui_font] default(empty setting) -> [%s]\n", autoFace.c_str());
    if (!def.empty()) CHECK(autoFace == def);

    plat::set_ui_font_setting("Segoe UI");
    const std::string segFace = widgets::resolved_family(f);
    std::printf("[ui_font] setting=Segoe UI -> [%s]\n", segFace.c_str());
    CHECK(segFace == "Segoe UI");

    // 指定不存在的族：不能返回空字体（仍要走系统兜底）。
    widgets::Font missing;
    missing.px = 14;
    missing.face = L"SR No Such Family 9f3a";
    const std::string missingFace = widgets::resolved_family(missing);
    std::printf("[ui_font] missing family -> [%s]\n", missingFace.c_str());
    CHECK(!missingFace.empty());

    plat::set_ui_font_setting(std::string());
    if (g_fail == 0) std::printf("test_ui_font: OK\n");
    return g_fail == 0 ? 0 : 1;
}
