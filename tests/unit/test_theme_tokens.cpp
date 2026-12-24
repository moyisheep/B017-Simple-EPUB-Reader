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
    // 2026-12-23 设计系统 v2（spec §1）：三级灰改取 ink3 规范值
    // （Paper #858585 / Sepia #8C8272 / Ink #737373），语义色不变。
    case theme::SEPIA:
        return Expect{ rgb(107, 95, 77), rgb(158, 47, 34), rgb(122, 84, 16), rgb(44, 99, 64) };
    case theme::DARK:
        return Expect{ rgb(143, 143, 143), rgb(224, 147, 138), rgb(214, 168, 94), rgb(134, 188, 150) };
    case theme::GREEN:
        return Expect{ rgb(86, 97, 74), rgb(150, 48, 31), rgb(110, 76, 14), rgb(53, 102, 63) };
    case theme::CONTRAST:
        // SIMP-65：Contrast 语义色对纯黑从 2.97–3.10 提到 ≥6.9。
        return Expect{ rgb(168, 168, 168), rgb(233, 112, 94), rgb(224, 137, 74), rgb(127, 203, 152) };
    default:
        return Expect{ rgb(110, 110, 110), rgb(163, 51, 39), rgb(122, 84, 16), rgb(44, 99, 64) };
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
        { "hit_bg", &t.hit_bg },
        { "text_muted", &t.text_muted },
        { "rule_strong", &t.rule_strong },
        { "border_control", &t.border_control },
        { "surface_sunken", &t.surface_sunken },
        { "danger", &t.danger },
        { "warning", &t.warning },
        { "success", &t.success },
        // v4 系统级语义（按「类别_级别」命名，不含控件名）
        { "bg_elevated", &t.bg_elevated },
        { "bg_row_active", &t.bg_row_active },
        { "focus_ring", &t.focus_ring },
        { "shadow_rgb", &t.shadow_rgb },
        // 目录批新增（43 的 derive_toc_tiers）：单源派生，值由主题表算好存起来。
        // 不登记进来这条守卫就会红——这正是它存在的意义（新增 token 的 alpha 必须有人查）。
        { "ink_1", &t.ink_1 },
        { "ink_2", &t.ink_2 },
        { "ink_3", &t.ink_3 },
        { "rule_hairline", &t.rule_hairline },
        { "accent_hit", &t.accent_hit },
    };
    // F6：kFieldCount 只锁「字段数」，锁不住「顺序与取值」。新增 token 时若忘了登记进
    // 这张表，它的 alpha 就没人查（空 token 又会静默变黑）——这里让漏登记直接编不过。
    const std::size_t n_fields = sizeof(fields) / sizeof(fields[0]);
    const std::size_t k_colors = static_cast<std::size_t>(theme::ThemeTokens::kFieldCount - 1);
    if (n_fields != k_colors) {
        std::printf("FAIL %s: 字段表 %zu 项，kFieldCount 要求 %zu 个颜色字段"
                    "（新增 token 必须登记进本表，否则 alpha=0 无人查）\n",
                    who, n_fields, k_colors);
        ++g_fail;
    }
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
    // 目录三级文字栈 / 发丝线 / 命中字色的硬判据（决策表 C 组）。
    // 敏感常量：发丝线是编译期常量、余量只有 0.05，改主题必须复算这几条期望值。
    struct CrCheck { const char* name; ColorRGBA8 fg; ColorRGBA8 bg; float min; };
    const CrCheck checks[] = {
        { "ink_1/bg_row_active", t.ink_1, t.bg_row_active, 4.5f },
        { "ink_2/bg_row_active", t.ink_2, t.bg_row_active, 4.5f },
        { "ink_3/bg_row_active", t.ink_3, t.bg_row_active, 4.5f },  // 当前行填充后仍须 ≥4.5
        { "ink_1/window_bg", t.ink_1, t.window_bg, 6.0f },
        { "rule_hairline/window_bg", t.rule_hairline, t.window_bg, 1.70f },
        { "rule_hairline/bg_row_active", t.rule_hairline, t.bg_row_active, 1.15f },
        { "accent_hit/accent_soft", t.accent_hit, t.accent_soft, 4.5f },
        { "accent_hit/window_bg", t.accent_hit, t.window_bg, 4.5f },
        // 控件边界（输入框/按钮/复选）对窗底 ≥3.0（WCAG 1.4.11）。
        { "border_control/window_bg", t.border_control, t.window_bg, 3.0f },
    };
    for (const CrCheck& c : checks) {
        const float v = theme::contrast_ratio(c.fg, c.bg);
        if (v < c.min) {
            std::printf("FAIL %s: CR(%s)=%.2f < %.2f\n", who, c.name, static_cast<double>(v),
                        static_cast<double>(c.min));
            ++g_fail;
        }
    }
}

} // namespace

int main()
{
    // 字段数守卫：ThemeTokens 只有 19×ColorRGBA8 + 1×Color4F，sizeof 可反推字段数。
    // v4：末尾多了 bool is_dark，结构体按 4 字节对齐补齐 ⇒ 公式补 sizeof(int)。
    const std::size_t expect_size =
        (theme::ThemeTokens::kFieldCount - 1) * sizeof(ColorRGBA8) + sizeof(Color4F) + sizeof(int);
    CHECK(sizeof(theme::ThemeTokens) == expect_size);

    // ---- 量具自证（SIMP-73 F2）：对比度参考值全是独立算术常数 ----
    // 五套主题的验收全部调用生产函数 theme::contrast_ratio（Theme.cpp），反伽马常数
    // （0.04045 / 12.92 / 2.4）一旦写错，五主题会集体「通过」。这组 WCAG 参考值按
    // 相对亮度定义手算，与实现无关（容差 0.01）：
    //   #000000:#FFFFFF = (1.05)/(0.05)                    = 21.000
    //   #767676:#FFFFFF = 1.05 / (0.18116 + 0.05)          = 4.542
    //   #595959:#FFFFFF = 1.05 / (0.09990 + 0.05)          = 7.005
    // 顺带把「按纯白算 4.54」这条口径钉死：同一 #767676 落在主题实底色上更低——
    //   Sepia rgb(241,233,216) = 3.761、Green rgb(230,234,223) = 3.720。
    {
        struct Ref {
            const char* name;
            ColorRGBA8 fg, bg;
            float want;
        };
        auto gray = [](int v) { return ColorRGBA8{ 255, static_cast<std::uint8_t>(v),
                                                  static_cast<std::uint8_t>(v),
                                                  static_cast<std::uint8_t>(v) }; };
        auto rgb255 = [](int r, int g, int b) {
            return ColorRGBA8{ 255, static_cast<std::uint8_t>(r), static_cast<std::uint8_t>(g),
                               static_cast<std::uint8_t>(b) };
        };
        const Ref refs[] = {
            { "#000000:#FFFFFF", gray(0), gray(255), 21.000f },
            { "#767676:#FFFFFF", gray(118), gray(255), 4.542f },
            { "#595959:#FFFFFF", gray(89), gray(255), 7.005f },
            { "#767676:Sepia#F1E9D8", gray(118), rgb255(241, 233, 216), 3.761f },
            { "#767676:Green#E6EADF", gray(118), rgb255(230, 234, 223), 3.720f },
        };
        for (const Ref& r : refs) {
            const float got = theme::contrast_ratio(r.fg, r.bg);
            const float d = got > r.want ? got - r.want : r.want - got;
            std::printf("wcag: %-22s got=%.4f want=%.3f d=%.4f\n", r.name, got, r.want, d);
            if (d > 0.01f) {
                std::printf("FAIL wcag: %s 偏离 %.4f > 0.01（量具坏了 ⇒ 五主题验收作废）\n",
                            r.name, d);
                ++g_fail;
            }
        }
    }

    // ---- 颜色通道顺序自证（SIMP-73 F6）----
    // ColorRGBA8 的构造是 (A, R, G, B)，alpha 在**第一位**；kFieldCount 只锁字段数，
    // 不锁顺序与取值。这里用「构造参数 vs 成员」与「已知 hex token 反查」两路锁住。
    {
        const ColorRGBA8 probe = ColorRGBA8(7, 11, 13, 17);
        CHECK(probe.a == 7 && probe.r == 11 && probe.g == 13 && probe.b == 17);
        const theme::ThemeTokens light = theme::preset_tokens(theme::LIGHT);
        // Paper ink = #171717：三通道同值且不透明 ⇒ 若 A/R 位置互换会立刻红。
        CHECK(light.text_primary.a == 255);
        CHECK(light.text_primary.r == 23 && light.text_primary.g == 23 &&
              light.text_primary.b == 23);
    }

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

        // v4（C6）：系统级语义 token 的三条可量化判据。
        //   1) 主文字对比度 ≥ 7（AAA 正文）；
        //   2) 三级灰对比度 ≥ 3（三级灰是「微注释/页码」这个角色，spec 自己的
        //      ink3 #858585 在 Paper 上只有 3.69 —— 4.5 会把现有五套主题里
        //      三套的辅助文字判红，属另一条改动，这里先锁住角色下限并逐套报数）；
        //   3) 抬升面必须与画布不同（相同等于没有层级）。
        {
            const float cr_ink = theme::contrast_ratio(t.text_primary, t.window_bg);
            const float cr_muted = theme::contrast_ratio(t.text_muted, t.window_bg);
            std::printf("v4: %-8s ink/bg=%.2f muted/bg=%.2f elevated=(%u,%u,%u) dark=%d\n",
                        preset_name(id), cr_ink, cr_muted, t.bg_elevated.r, t.bg_elevated.g,
                        t.bg_elevated.b, t.is_dark ? 1 : 0);
            CHECK(cr_ink >= 7.0f);
            CHECK(cr_muted >= 2.9f);   // 角色下限（Contrast 恰好 3.00，留给浮点余量）
            CHECK(!same(t.bg_elevated, t.window_bg));
            CHECK(!same(t.bg_row_active, t.window_bg));
            CHECK(!same(t.bg_row_active, t.hover_bg));   // 当前项必须比 hover 重一档
            // 抬升面的灰阶必须朝「离画布更远」的方向（亮主题更亮、暗主题更亮一档）。
            // 抬升面必须与画布**可辨**（≥3 亮度单位）；方向按主题走（Paper 比纯白低一档、
            // Sepia 比底色亮一档），所以只判幅度不判符号。
            const float dl_elev = theme::luma(t.bg_elevated) - theme::luma(t.window_bg);
            CHECK((dl_elev < 0.0f ? -dl_elev : dl_elev) >= 3.0f);
            // 别名口径（v4）：抬升面 / 强描边 / 焦点环三项必须与既有字段同值。
            CHECK(same(t.find_popup_bg, t.bg_elevated));
            CHECK(same(t.find_popup_border, t.rule_strong));
            CHECK(same(t.find_popup_focus, t.focus_ring));
            // hover 底必须是中性的（向正文色偏），且真的偏离画布 ≥3 亮度：
            // 混强调色的旧口径在彩色主题下会把每一行都染色。
            const float dh = theme::luma(t.hover_bg) - theme::luma(t.window_bg);
            const float dh_ink = theme::luma(t.hover_bg) - theme::luma(t.text_primary);
            CHECK((dh < 0.0f ? -dh : dh) >= 3.0f);
            CHECK((dh < 0.0f) == (dh_ink > 0.0f));   // 落在 bg 与 ink 之间（中性）
            CHECK(!same(t.hover_bg, t.accent_soft));
            const theme::SurfaceSpec ov = theme::surface_spec(t, theme::Elevation::Overlay);
            CHECK(same(ov.fill, t.bg_elevated));
            CHECK(same(ov.border, t.rule_strong));
            CHECK(ov.shadow_alpha == (t.is_dark ? 0.35f : 0.08f));
        }

        // v7：命中底的可量化判据（Captain 2026-12-20 定调）。
        //   · 不透明度固定 140（token 自带，渲染侧不再硬编码）；
        //   · 叠到正文底色后与页面的明度差 ≥ 20/255（10 太弱，一眼看不出）；
        //   · 命中区文字对比度 ≥ 4.5:1，且靠「文字像素不叠」保证——这里同时锁住
        //     遮罩权重在字色上为 0、在页面底色上为 1，两个分支都真的走得到。
        {
            const ColorRGBA8 page{ 255,
                static_cast<std::uint8_t>(t.content_bg.r * 255.0f + 0.5f),
                static_cast<std::uint8_t>(t.content_bg.g * 255.0f + 0.5f),
                static_cast<std::uint8_t>(t.content_bg.b * 255.0f + 0.5f) };
            const ColorRGBA8 band = theme::blend_hit_over(page, t);
            const float dl = theme::luma(band) - theme::luma(page);
            const float d = dl < 0.0f ? -dl : dl;
            const float cr = theme::contrast_ratio(t.text_primary, band);
            const float w_text = theme::hit_mask_weight(theme::luma(t.text_primary), theme::luma(page));
            const float w_page = theme::hit_mask_weight(theme::luma(page), theme::luma(page));
            std::printf("hit: %-8s alpha=%u band=(%u,%u,%u) dL=%.1f textCR=%.2f w_text=%.2f w_page=%.2f\n",
                        preset_name(id), static_cast<unsigned>(t.hit_bg.a), band.r, band.g, band.b,
                        d, cr, w_text, w_page);
            CHECK(t.hit_bg.a == 140);
            CHECK(d >= 20.0f);
            CHECK(cr >= 4.5f);
            CHECK(w_text == 0.0f);
            CHECK(w_page == 1.0f);
            // 命中底不得与选区底色同值（两者语义不同，混同后无法各自调强度）。
            CHECK(!(t.hit_bg.r == t.accent_soft.r && t.hit_bg.g == t.accent_soft.g &&
                    t.hit_bg.b == t.accent_soft.b));
        }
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
