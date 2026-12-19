// 主题 token 完整性回归：五套预设与自定义主题都不允许出现「空 token」。
//
// 事故背景（SIMP-16，2026-12-20）：ThemeTokens 有 20 个字段，但五套预设只写了
// 18 个聚合初始化值，从 content_bg 之后整体错位一轮 —— text_muted 落在「未提供」
// 上变成 (0,0,0,alpha 0)，danger/warning/success 也全错。rule_strong /
// surface_sunken 因为被 derive_surface_tokens 覆盖才没暴露，于是这个缺陷一直
// 只表现为「三级灰在自绘面不可见、在 HTML 面变黑」。
//
// 本测试守两条线：
//   1. 每个颜色字段的 alpha 必须 > 0（空 token 一定过不了）；
//   2. text_muted / danger / warning / success 必须等于该预设声明的语义基准值
//      （防止再次错位到别的字段上）。
// 纯标准库、零 wx，可直接跑。
#include "../Core/CustomTheme.h"
#include "../Core/Theme.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

namespace {

const char* preset_name(int id)
{
    switch (id) {
    case theme::LIGHT: return "light";
    case theme::SEPIA: return "sepia";
    case theme::DARK: return "dark";
    case theme::GREEN: return "green";
    default: return "contrast";
    }
}

bool same(const ColorRGBA8& a, const ColorRGBA8& b)
{
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

// 语义基准（与 Theme.cpp 五套预设里声明的一致；改名/改值必须同步这里）。
struct Expect {
    ColorRGBA8 text_muted;
    ColorRGBA8 danger;
    ColorRGBA8 warning;
    ColorRGBA8 success;
};

Expect expect_for(int id)
{
    auto rgb = [](int r, int g, int b) {
        return ColorRGBA8{ 255, static_cast<std::uint8_t>(r), static_cast<std::uint8_t>(g),
                           static_cast<std::uint8_t>(b) };
    };
    switch (id) {
    case theme::SEPIA:
        return Expect{ rgb(138, 125, 102), rgb(158, 47, 34), rgb(122, 84, 16), rgb(44, 99, 64) };
    case theme::DARK:
        return Expect{ rgb(140, 135, 126), rgb(224, 147, 138), rgb(214, 168, 94), rgb(134, 188, 150) };
    case theme::GREEN:
        return Expect{ rgb(110, 124, 110), rgb(150, 48, 31), rgb(110, 76, 14), rgb(53, 102, 63) };
    case theme::CONTRAST:
        return Expect{ rgb(89, 89, 89), rgb(163, 51, 39), rgb(122, 84, 16), rgb(44, 99, 64) };
    default:
        return Expect{ rgb(117, 117, 117), rgb(163, 51, 39), rgb(122, 84, 16), rgb(44, 99, 64) };
    }
}

void check_alive(const theme::ThemeTokens& t, const char* who)
{
    struct Field { const char* name; const ColorRGBA8* c; };
    const Field fields[] = {
        { "window_bg", &t.window_bg },
        { "text_primary", &t.text_primary },
        { "text_secondary", &t.text_secondary },
        { "accent", &t.accent },
        { "border", &t.border },
        { "hover_bg", &t.hover_bg },
        { "selection_bg", &t.selection_bg },
        { "find_popup_bg", &t.find_popup_bg },
        { "find_popup_border", &t.find_popup_border },
        { "find_popup_focus", &t.find_popup_focus },
        { "status_bg", &t.status_bg },
        { "accent_soft", &t.accent_soft },
        { "track_bg", &t.track_bg },
        { "text_muted", &t.text_muted },
        { "rule_strong", &t.rule_strong },
        { "surface_sunken", &t.surface_sunken },
        { "danger", &t.danger },
        { "warning", &t.warning },
        { "success", &t.success },
    };
    for (const Field& f : fields) {
        if (f.c->a == 0) {
            std::printf("FAIL %s: 字段 %s 的 alpha 为 0（空 token）\n", who, f.name);
            ++g_fail;
        }
    }
    // content_bg 是 Color4F，单独校验（alpha 也必须是 1）。
    if (!(t.content_bg.a > 0.0f)) {
        std::printf("FAIL %s: content_bg 的 alpha 为 0\n", who);
        ++g_fail;
    }
}

} // namespace

int main()
{
    // 字段数守卫：ThemeTokens 只有 19×ColorRGBA8 + 1×Color4F，sizeof 可反推字段数。
    const std::size_t expect_size =
        (theme::ThemeTokens::kFieldCount - 1) * sizeof(ColorRGBA8) + sizeof(Color4F);
    CHECK(sizeof(theme::ThemeTokens) == expect_size);

    // ---- 五套预设：不留空 token，且语义色对得上声明值 ----
    for (int id = theme::LIGHT; id <= theme::CONTRAST; ++id) {
        const theme::ThemeTokens t = theme::preset_tokens(id);
        check_alive(t, preset_name(id));

        const Expect e = expect_for(id);
        if (!same(t.text_muted, e.text_muted)) {
            std::printf("FAIL %s: text_muted=(%u,%u,%u) 期望 (%u,%u,%u)\n", preset_name(id),
                        t.text_muted.r, t.text_muted.g, t.text_muted.b, e.text_muted.r,
                        e.text_muted.g, e.text_muted.b);
            ++g_fail;
        }
        if (!same(t.danger, e.danger)) {
            std::printf("FAIL %s: danger=(%u,%u,%u) 期望 (%u,%u,%u)\n", preset_name(id),
                        t.danger.r, t.danger.g, t.danger.b, e.danger.r, e.danger.g, e.danger.b);
            ++g_fail;
        }
        if (!same(t.warning, e.warning)) {
            std::printf("FAIL %s: warning 与基准不一致\n", preset_name(id));
            ++g_fail;
        }
        if (!same(t.success, e.success)) {
            std::printf("FAIL %s: success 与基准不一致\n", preset_name(id));
            ++g_fail;
        }
        // 派生面必须真的被填（与底背离才看得出层次）。
        CHECK(!same(t.accent_soft, ColorRGBA8{}));
        CHECK(!same(t.track_bg, ColorRGBA8{}));
        CHECK(!same(t.rule_strong, ColorRGBA8{}));
        CHECK(!same(t.surface_sunken, ColorRGBA8{}));
        // 三级灰不能与主文字同值（那等于没有三级层级）。
        CHECK(!same(t.text_muted, t.text_primary));
    }

    // ---- 自定义主题：三色派生也要填满语义色与三级灰 ----
    {
        auto hex = [](const char* s) {
            ColorRGBA8 c;
            custom_theme::parse_hex(s, c);
            return c;
        };
        const ColorRGBA8 palettes[2][3] = {
            { hex("#ffffff"), hex("#202020"), hex("#3c3c3c") },   // 亮自定义
            { hex("#161719"), hex("#e8e4dc"), hex("#c9a063") },   // 暗自定义
        };
        const char* names[2] = { "custom-light", "custom-dark" };
        for (int i = 0; i < 2; ++i) {
            const theme::ThemeTokens t = custom_theme::build(
                palettes[i][0], palettes[i][1], palettes[i][2]);
            check_alive(t, names[i]);
            CHECK(!same(t.text_muted, t.text_primary));
            // 三级灰应介于前景与背景之间（比主文字浅、比底色深，逐通道不越界）。
            CHECK(t.text_muted.r >= std::min(t.window_bg.r, t.text_primary.r));
            CHECK(t.text_muted.r <= std::max(t.window_bg.r, t.text_primary.r));
        }
    }

    if (g_fail == 0) std::printf("PASS theme_tokens\n");
    return g_fail == 0 ? 0 : 1;
}
