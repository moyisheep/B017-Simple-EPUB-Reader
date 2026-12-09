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

    // 2) 变量口径：三层背景 / 两级文字 / 单一强调色 / 派生色 / 细线
    const char* const kVars[] = {
        "var(--sr-bg)", "var(--sr-inset)", "var(--sr-card)",
        "var(--sr-text)", "var(--sr-text2)",
        "var(--sr-accent)", "var(--sr-accent-soft)", "var(--sr-track)",
        "var(--sr-border)",
    };
    for (const char* v : kVars) CHECK(contains(css, v));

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
