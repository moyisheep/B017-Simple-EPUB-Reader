// UI 重设计批 1：共享 UI CSS 片段守护。
//   1) 必备类名齐全（页面模板依赖这些选择器）。
//   2) 只依赖 HtmlPanel 注入的 --sr-* 变量：无颜色字面量（#hex / rgb() / rgba()）。
//   3) 极简口径：无渐变、无阴影。
//   4) 幂等：两次调用结果一致。

#include "../App/HtmlCss.h"
#include "../Core/Theme.h"
#include "../Platform/Platform.h"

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
    const std::string css = html_css::base();

    CHECK(!css.empty());
    CHECK(css == html_css::base());   // 幂等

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

    // 1b-2) SIMP-123：界面（UI）字体设置 —— base() 末尾追加动态 --sr-sans 与 body 规则，
    //       设置族排在字体栈最前（Windows 默认微软雅黑 UI）。
    CHECK(contains(css, "body{font-family:var(--sr-sans);}"));
    {
        const std::string def = plat::ui_font_default();
        if (!def.empty()) CHECK(css.find("\"" + def + "\"") != std::string::npos);
        plat::set_ui_font_setting("Segoe UI");
        const std::string dyn = html_css::base();
        CHECK(dyn.find(":root{--sr-sans:\"Segoe UI\"") != std::string::npos);
        plat::set_ui_font_setting(std::string());
    }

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
        const ColorRGBA8 k0 = theme::mix_rgb(a, b, 0.f);
        const ColorRGBA8 k1 = theme::mix_rgb(a, b, 1.f);
        CHECK(k0.r == a.r && k0.g == a.g && k0.b == a.b);          // 边界：k=0 严格等于 a
        CHECK(k1.r == b.r && k1.g == b.g && k1.b == b.b);          // 边界：k=1 严格等于 b
        const ColorRGBA8 kNeg = theme::mix_rgb(a, b, -5.f);
        const ColorRGBA8 kBig = theme::mix_rgb(a, b, 5.f);
        CHECK(kNeg.r == a.r && kNeg.b == a.b);                     // 反向：越界下夹紧到 a
        CHECK(kBig.r == b.r && kBig.b == b.b);                     // 反向：越界上夹紧到 b
        const ColorRGBA8 kMid = theme::mix_rgb(a, b, 0.5f);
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

    // 5) 内置换底与部署 assets/ui/base.css 同一事实（SIMP-94）：letter-spacing 在 12-22
    //    已从 assets 全部删除，内置副本若留着就会在「base.css 缺失」时改变字距。
    CHECK(!contains(css, "letter-spacing"));

    // 6) 主题变量（SIMP-94 配色门）：卡片底取抬升面（与自绘卡同 token）；图标环取焦点环。
    //    旧实现分别是 content_bg（Paper 下与 body 同色，CR 1.00）与 mix(bg,ink,25%)。
    {
        theme::ThemeTokens t{};
        t.window_bg = ColorRGBA8::rgb(255, 255, 255);
        t.content_bg = Color4F{ 1.f, 1.f, 1.f, 1.f };
        t.bg_elevated = ColorRGBA8::rgb(250, 250, 250);
        t.focus_ring = ColorRGBA8::rgb(60, 60, 60);
        const std::string vars = html_css::theme_vars(t);
        CHECK(contains(vars, "--sr-card:#FAFAFA;"));
        CHECK(!contains(vars, "--sr-card:#FFFFFF;"));   // content_bg 不得再进 --sr-card
        CHECK(contains(vars, "--sr-ring:#3C3C3C;"));
    }

    if (g_fail == 0) std::printf("test_html_css: OK\n");
    return g_fail == 0 ? 0 : 1;
}
