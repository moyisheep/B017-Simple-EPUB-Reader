// F7：自定义主题 hex 解析与 token 派生回归（纯内存，无 wx）。
#include "../Core/CustomTheme.h"

#include <cstdio>
#include <string>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

int main()
{
    using namespace custom_theme;

    ColorRGBA8 c;
    CHECK(parse_hex("#fafafa", c));
    CHECK(c.r == 250 && c.g == 250 && c.b == 250 && c.a == 255);
    CHECK(parse_hex("202020", c));
    CHECK(c.r == 32 && c.g == 32 && c.b == 32);
    CHECK(parse_hex("#abc", c));   // 3 位简写 → #aabbcc
    CHECK(c.r == 170 && c.g == 187 && c.b == 204);
    CHECK(parse_hex("#EEA566", c)); // 大小写
    CHECK(c.r == 238 && c.g == 165 && c.b == 102);

    CHECK(!parse_hex("", c));
    CHECK(!parse_hex("#zzzzzz", c));
    CHECK(!parse_hex("#12345", c));   // 长度错
    CHECK(!parse_hex("1234567", c));

    // 派生 token：主文字=前景；正文底=背景；选中/悬停与背景有区分。
    const ColorRGBA8 bg{255, 250, 250, 250};
    const ColorRGBA8 fg{255, 32, 32, 32};
    const ColorRGBA8 ac{255, 238, 165, 102};
    ThemeTokens t = build(bg, fg, ac);
    CHECK(t.text_primary.r == 32 && t.text_primary.g == 32 && t.text_primary.b == 32);
    CHECK(t.accent.r == 238);
    // 输入背景 rgb=250（0.980），content_bg 按 bg 归一化，应接近纯白。
    CHECK(t.content_bg.r > 0.97f && t.content_bg.g > 0.97f && t.content_bg.b > 0.97f);
    CHECK(t.window_bg.r == 250);
    // 次要文字应介于前景与背景之间（混合结果）。
    CHECK(t.text_secondary.r > t.text_primary.r && t.text_secondary.r < t.window_bg.r);
    // 选中色由背景向强调混合，应不同于纯背景。
    CHECK(!(t.selection_bg.r == bg.r && t.selection_bg.g == bg.g && t.selection_bg.b == bg.b));
    // 状态栏底色接近背景但非完全相同（向前景微混）。
    CHECK(t.status_bg.r <= bg.r);

    // AppSettings 便捷入口。
    std::string bg_hex, fg_hex, ac_hex;
    CHECK(!has_colors(bg_hex, fg_hex, ac_hex));
    ThemeTokens out;
    CHECK(!build_from_settings(bg_hex, fg_hex, ac_hex, out));
    bg_hex = "#fafafa";
    fg_hex = "#202020";
    ac_hex = "#eea566";
    CHECK(has_colors(bg_hex, fg_hex, ac_hex));
    CHECK(build_from_settings(bg_hex, fg_hex, ac_hex, out));
    CHECK(out.text_primary.r == 32);

    if (g_fail == 0) { std::printf("test_custom_theme: ALL PASS\n"); return 0; }
    std::printf("test_custom_theme: %d FAILURE(S)\n", g_fail);
    return 1;
}
