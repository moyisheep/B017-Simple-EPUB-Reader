// UI 重设计批 1：共享 UI CSS 片段守护。
//   1) 必备类名齐全（页面模板依赖这些选择器）。
//   2) 只依赖 HtmlPanel 注入的 --sr-* 变量：无颜色字面量（#hex / rgb() / rgba()）。
//   3) 极简口径：无渐变、无阴影。
//   4) 幂等：两次调用结果一致。

#include "../App/UiCss.h"

#include <cstdio>
#include <string>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

static bool contains(const std::string& s, const char* needle)
{
    return s.find(needle) != std::string::npos;
}

int main()
{
    const std::string css = ui_css::base();

    CHECK(!css.empty());
    CHECK(css == ui_css::base());   // 幂等

    // 1) 类名齐全
    const char* const kClasses[] = {
        ".sr-page", ".sr-h1", ".sr-h2", ".sr-display", ".sr-eyebrow", ".sr-sub",
        ".sr-label", ".sr-hairline", ".sr-card", ".sr-inset", ".sr-row", ".sr-kv",
        ".sr-num", ".sr-muted", ".sr-btn", ".sr-btn-primary", ".sr-track", ".sr-bar",
        ".sr-list", ".sr-selected", ".sr-chip", ".sr-stats", ".sr-hint",
    };
    for (const char* cls : kClasses) CHECK(contains(css, cls));

    // 1b) 统一 UI 字体栈（无裸 sans-serif；Windows 落到 Segoe UI 系）。
    CHECK(contains(css, "Segoe UI Variable Text"));
    CHECK(!contains(css, "font-family:sans-serif"));

    // 1a) 控件状态矩阵（规范 §12.1）：五态伪类齐全，且只用 --sr-st-* 派生色。
    const char* const kStates[] = { ":hover", ":active", ":disabled", ":focus" };
    for (const char* st : kStates) CHECK(contains(css, st));
    CHECK(contains(css, "var(--sr-st-press)"));
    CHECK(contains(css, "var(--sr-st-disabled)"));
    CHECK(contains(css, "outline-offset:2px"));   // 焦点环画在盒子外，不占布局

    // 2) 变量口径：三层背景 / 两级文字 / 单一强调色 / 派生色 / 细线
    const char* const kVars[] = {
        "var(--sr-bg)", "var(--sr-inset)", "var(--sr-card)",
        "var(--sr-text)", "var(--sr-text2)",
        "var(--sr-accent)", "var(--sr-accent-soft)", "var(--sr-track)",
        "var(--sr-border)",
    };
    for (const char* v : kVars) CHECK(contains(css, v));

    // 2b) mix_rgb：边界与反向用例（k=0 取 a、k=1 取 b、越界夹紧）。
    {
        const ColorRGBA8 a{ 10, 20, 30, 255 };
        const ColorRGBA8 b{ 200, 100, 40, 255 };
        const ColorRGBA8 k0 = ui_css::mix_rgb(a, b, 0.f);
        const ColorRGBA8 k1 = ui_css::mix_rgb(a, b, 1.f);
        CHECK(k0.r == a.r && k0.g == a.g && k0.b == a.b);          // 边界：k=0 严格等于 a
        CHECK(k1.r == b.r && k1.g == b.g && k1.b == b.b);          // 边界：k=1 严格等于 b
        const ColorRGBA8 kNeg = ui_css::mix_rgb(a, b, -5.f);
        const ColorRGBA8 kBig = ui_css::mix_rgb(a, b, 5.f);
        CHECK(kNeg.r == a.r && kNeg.b == a.b);                     // 反向：越界下夹紧到 a
        CHECK(kBig.r == b.r && kBig.b == b.b);                     // 反向：越界上夹紧到 b
        const ColorRGBA8 kMid = ui_css::mix_rgb(a, b, 0.5f);
        CHECK(kMid.r > a.r && kMid.r < b.r);                       // 中值落在两端之间
    }

    // 3) 禁止颜色字面量与装饰性效果
    CHECK(!contains(css, "#"));
    CHECK(!contains(css, "rgb("));
    CHECK(!contains(css, "rgba("));
    CHECK(!contains(css, "gradient"));
    CHECK(!contains(css, "box-shadow"));
    CHECK(!contains(css, "text-shadow"));

    // 4) 圆角统一 6px
    CHECK(contains(css, "border-radius:6px"));

    if (g_fail == 0) std::printf("test_ui_css: OK\n");
    return g_fail == 0 ? 0 : 1;
}
