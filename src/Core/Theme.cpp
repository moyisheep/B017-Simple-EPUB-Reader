#include "Theme.h"

#include <atomic>
#include <cmath>
#include <cstdint>

// C2 主题系统实现。五套预设覆盖报告 05 的 token 清单。
// 阶段 B 分层解耦：本 TU 只做纯 token 派生（ThemeState / state()，见下），不再依赖
// AppSettings 全局、不回写 g_cfg；全局配置镜像（theme_id/night_mode/
// background_color）由 App 层 app_theme 适配器负责回写。

namespace theme {

namespace {

// B1：8bit token 构造（A,R,G,B 序，不依赖 Win32 RGB 宏）
inline ColorRGBA8 rgb(int r, int g, int b)
{
    return ColorRGBA8{ 255,
        static_cast<std::uint8_t>(r), static_cast<std::uint8_t>(g), static_cast<std::uint8_t>(b) };
}

ThemeTokens make_light()
{
    // Paper（设计系统 v2 §1，Gemini Helium 定稿，唯一数值来源：
    // docs/design-spec-v1.md）：bg #FFFFFF / surface #FAFAFA / border #E6E6E6 /
    // borderHi #D4D4D4 / ink #171717 / ink2 #5C5C5C / ink3 #858585 / accent #1F1F1F。
    // 禁彩色强调：accent 只做进度/选中/按钮底。
    ThemeTokens t;
    t.window_bg = rgb(255, 255, 255);         // bg
    t.text_primary = rgb(23, 23, 23);         // ink
    t.text_secondary = rgb(92, 92, 92);       // ink2
    t.accent = rgb(31, 31, 31);               // accent
    t.border = rgb(230, 230, 230);            // border
    t.hover_bg = rgb(247, 247, 247);          // mix(bg, ink, 3.5%)，非规范色
    t.selection_bg = rgb(232, 232, 232);      // derive 覆盖为 accent_soft
    t.find_popup_bg = rgb(250, 250, 250);     // surface
    t.find_popup_border = rgb(212, 212, 212); // borderHi
    t.find_popup_focus = rgb(31, 31, 31);
    t.status_bg = rgb(250, 250, 250);         // surface
    t.content_bg = Color4F{ 1.f, 1.f, 1.f, 1.f };
    t.text_muted = rgb(110, 110, 110);   // ink3 #6E6E6E（spec §20.4 校准值，对比度 ≥4.5）
    t.danger = rgb(163, 51, 39);
    t.warning = rgb(122, 84, 16);
    t.success = rgb(44, 99, 64);
    // v4 系统级语义（Paper = spec §1）：抬升面比白底低一档，叠色取黑。
    t.bg_elevated = rgb(250, 250, 250);
    t.bg_row_active = rgb(239, 239, 239);   // #EFEFEF（spec：当前项整行底）
    t.focus_ring = rgb(60, 60, 60);
    t.shadow_rgb = rgb(0, 0, 0);
    t.is_dark = false;
    // 派生面（accent_soft / track_bg / selection_bg / rule_strong / surface_sunken）
    // 就地填满：预设不允许留空字段，读 token 的一方不必假设「先 derive 再用」。
    derive_surface_tokens(t);
    // 规范里「区块边线」就是 borderHi：派生值 mix(bg, ink, 16%) = #D8D8D8 差 4 级，
    // 按规范钉死。
    t.rule_strong = rgb(212, 212, 212);
    t.border_control = rgb(148, 148, 148);    // #949494，对窗底 3.03（控件边界 ≥3.0）
    // 别名口径（v4）：强描边与弹层边线是同一个语义，只留 rule_strong 一份值。
    t.find_popup_border = t.rule_strong;
    return t;
}

ThemeTokens make_sepia()
{
    // Sepia（设计系统 v2 §1）：bg #F4EDE0 / surface #EBE2D1 / border #D6CBB8 /
    // borderHi #C7BFA9 / ink #2B241B / ink2 #63594B / ink3 #8C8272 / accent #3A3125。
    ThemeTokens t;
    t.window_bg = rgb(241, 233, 216);
    t.text_primary = rgb(59, 50, 38);
    t.text_secondary = rgb(105, 92, 71);      // #695C47（对窗底 5.40，SIMP-65）
    t.accent = rgb(140, 90, 36);
    t.border = rgb(222, 211, 188);
    t.hover_bg = rgb(235, 226, 206);
    t.selection_bg = rgb(232, 220, 196);
    t.find_popup_bg = rgb(247, 241, 227);
    t.find_popup_focus = rgb(140, 90, 36);
    t.status_bg = rgb(234, 225, 204);
    t.content_bg = Color4F{ 247.f / 255.f, 241.f / 255.f, 227.f / 255.f, 1.f };
    t.text_muted = rgb(107, 95, 77);      // ink3 #6B5F4D（spec §20.4 校准值，对比度 ≥4.5）
    // v4：Sepia 的抬升面按 spec §1 surface 口径（#FBF6EC），叠色取黑。
    t.bg_elevated = rgb(251, 246, 236);
    t.bg_row_active = rgb(223, 215, 198);
    t.focus_ring = rgb(140, 90, 36);
    t.shadow_rgb = rgb(0, 0, 0);
    t.is_dark = false;
    t.danger = rgb(158, 47, 34);
    t.warning = rgb(122, 84, 16);
    t.success = rgb(44, 99, 64);
    // 派生面（accent_soft / track_bg / selection_bg / rule_strong / surface_sunken）
    // 就地填满：预设不允许留空字段，读 token 的一方不必假设「先 derive 再用」。
    derive_surface_tokens(t);
    t.rule_strong = rgb(199, 191, 169);       // borderHi（规范值）
    t.border_control = rgb(142, 133, 119);    // #8E8577，对窗底 3.01
    // 别名口径（v4）：强描边与弹层边线是同一个语义，只留 rule_strong 一份值。
    t.find_popup_border = t.rule_strong;
    return t;
}

ThemeTokens make_dark()
{
    // Ink（设计系统 v2 §1）：bg #121212 / surface #1D1D1D / border #2D2D2D /
    // borderHi #424242 / ink #EDEDED / ink2 #A3A3A3 / ink3 #737373 / accent #E5E5E5。
    // accent 在中性暗色里是**浅色**（反色文字取 bg），所以「accent 底 + 文字」一律
    // 用 bg 当字色，不能按「浅 accent 配深字」另算一套。
    ThemeTokens t;
    t.window_bg = rgb(22, 23, 25);
    t.text_primary = rgb(231, 228, 222);
    t.text_secondary = rgb(183, 178, 168);
    t.accent = rgb(201, 160, 99);
    t.border = rgb(43, 44, 48);
    t.hover_bg = rgb(35, 36, 39);
    t.selection_bg = rgb(56, 48, 36);
    t.find_popup_bg = rgb(30, 31, 34);
    t.find_popup_focus = rgb(201, 160, 99);
    t.status_bg = rgb(26, 27, 29);
    t.content_bg = Color4F{ 28.f / 255.f, 29.f / 255.f, 32.f / 255.f, 1.f };
    t.text_muted = rgb(143, 143, 143);   // ink3 #8F8F8F（spec §20.4 校准值）
    // v4：Ink 的抬升面比 surface 再抬一层（#242424），叠色取白。
    t.bg_elevated = rgb(36, 36, 36);
    t.bg_row_active = rgb(51, 51, 51);      // #333333
    t.focus_ring = rgb(201, 160, 99);
    t.shadow_rgb = rgb(0, 0, 0);
    t.is_dark = true;
    t.danger = rgb(224, 147, 138);
    t.warning = rgb(214, 168, 94);
    t.success = rgb(134, 188, 150);
    // 派生面（accent_soft / track_bg / selection_bg / rule_strong / surface_sunken）
    // 就地填满：预设不允许留空字段，读 token 的一方不必假设「先 derive 再用」。
    derive_surface_tokens(t);
    t.rule_strong = rgb(66, 66, 66);          // borderHi（规范值）
    t.border_control = rgb(100, 100, 99);     // #646463，对窗底 3.03
    // 别名口径（v4）：强描边与弹层边线是同一个语义，只留 rule_strong 一份值。
    t.find_popup_border = t.rule_strong;
    return t;
}

ThemeTokens make_green()
{
    // 豆沙绿：保留抹茶底身份，强调色改苔绿，避免旧棕色发灰。
    ThemeTokens t;
    t.window_bg = rgb(230, 234, 223);
    t.text_primary = rgb(39, 48, 42);
    t.text_secondary = rgb(81, 96, 81);       // #516051（对窗底 5.47，SIMP-65）
    t.accent = rgb(79, 94, 58);
    t.border = rgb(207, 216, 197);
    t.hover_bg = rgb(224, 230, 216);
    t.selection_bg = rgb(217, 224, 207);
    t.find_popup_bg = rgb(237, 240, 230);
    t.find_popup_focus = rgb(79, 94, 58);
    t.status_bg = rgb(223, 229, 215);
    t.content_bg = Color4F{ 237.f / 255.f, 240.f / 255.f, 230.f / 255.f, 1.f };
    t.text_muted = rgb(86, 97, 74);      // ink3 #56614A（spec §20.4 校准值）
    // v4：Green 的抬升面 = 亮一档的抹茶底，叠色取黑。
    t.bg_elevated = rgb(237, 240, 230);
    t.bg_row_active = rgb(211, 215, 205);
    t.focus_ring = rgb(79, 94, 58);
    t.shadow_rgb = rgb(0, 0, 0);
    t.is_dark = false;
    t.danger = rgb(150, 48, 31);
    t.warning = rgb(110, 76, 14);
    t.success = rgb(53, 102, 63);
    // 派生面（accent_soft / track_bg / selection_bg / rule_strong / surface_sunken）
    // 就地填满：预设不允许留空字段，读 token 的一方不必假设「先 derive 再用」。
    derive_surface_tokens(t);
    t.border_control = rgb(129, 135, 127);    // #81877F，对窗底 3.01
    // 别名口径（v4）：强描边与弹层边线是同一个语义，只留 rule_strong 一份值。
    t.find_popup_border = t.rule_strong;
    return t;
}

ThemeTokens make_contrast()
{
    // 高对比度：无障碍规范保留纯黑/白/黄，不做审美弱化。
    ThemeTokens t;
    t.window_bg = rgb(0, 0, 0);
    t.text_primary = rgb(255, 255, 255);
    t.text_secondary = rgb(200, 200, 200);
    t.accent = rgb(255, 200, 0);
    t.border = rgb(120, 120, 120);
    t.hover_bg = rgb(40, 40, 40);
    t.selection_bg = rgb(120, 90, 20);
    t.find_popup_bg = rgb(0, 0, 0);
    t.find_popup_focus = rgb(255, 200, 0);
    t.status_bg = rgb(20, 20, 20);
    t.content_bg = Color4F{ 0.f, 0.f, 0.f, 1.f };
    t.text_muted = rgb(168, 168, 168);   // ink3 #A8A8A8（spec §20.4 校准值）
    // v4：高对比主题抬升面仍要「离纯黑一步」（#101010），叠色取白。
    t.bg_elevated = rgb(16, 16, 16);
    t.bg_row_active = rgb(41, 41, 41);
    t.focus_ring = rgb(255, 200, 0);
    t.shadow_rgb = rgb(0, 0, 0);
    t.is_dark = true;
    t.danger = rgb(233, 112, 94);    // #E9705E，对纯黑 6.94
    t.warning = rgb(224, 137, 74);   // #E0894A，对纯黑 7.85
    t.success = rgb(127, 203, 152);  // #7FCB98，对纯黑 10.90
    // 派生面（accent_soft / track_bg / selection_bg / rule_strong / surface_sunken）
    // 就地填满：预设不允许留空字段，读 token 的一方不必假设「先 derive 再用」。
    derive_surface_tokens(t);
    t.border_control = rgb(90, 90, 90);       // #5A5A5A，对纯黑 3.05
    // 别名口径（v4）：强描边与弹层边线是同一个语义，只留 rule_strong 一份值。
    t.find_popup_border = t.rule_strong;
    return t;
}

bool tokens_dark(const ThemeTokens& t)
{
    const auto& bg = t.content_bg;
    return 0.299f * bg.r + 0.587f * bg.g + 0.114f * bg.b < 0.5f;
}

// 主题态整体收进「首次使用即构造」的函数局部静态（有意不析构：退出期别的 TU
// 静态析构里仍可能读主题）。命名空间作用域的动态初始化顺序跨 TU 未定义，而
// current() 返回 tokens 的引用 ⇒ 任何新增 `static X x = theme::current();` 都会
// 读到全零 token（黑字黑底、不崩不报）。isocpp FAQ static-init-order。
struct ThemeState {
    ThemeTokens tokens;
    int id = LIGHT;
    // 已发布视图：UI 线程写、任意线程读。view 走 shared_ptr 原子操作给出
    // 一致的 token+夜间标志；dark 是给绘制热路径的廉价原子读（两处同时更新，
    // 单独使用各自自洽，不会被撕裂）。
    std::shared_ptr<const ThemeView> view;
    std::atomic<bool> dark{ false };
};

ThemeState& state()
{
    static ThemeState* s = [] {
        ThemeState* st = new ThemeState;
        st->tokens = make_light();
        derive_surface_tokens(st->tokens);
        const bool dark = tokens_dark(st->tokens);
        st->dark.store(dark, std::memory_order_relaxed);
        st->view = std::make_shared<const ThemeView>(ThemeView{ st->tokens, dark });
        return st;
    }();
    return *s;
}

void publish()
{
    ThemeState& st = state();
    auto v = std::make_shared<const ThemeView>(ThemeView{ st.tokens, tokens_dark(st.tokens) });
    const bool dark = v->dark;
    std::atomic_store_explicit(&st.view, std::move(v), std::memory_order_release);
    st.dark.store(dark, std::memory_order_release);
}

} // anonymous namespace

SurfaceSpec surface_spec(const ThemeTokens& t, Elevation e)
{
    SurfaceSpec s;
    switch (e) {
    case Elevation::Raised:
        s.fill = t.window_bg;
        s.border = t.border;
        return s;
    case Elevation::Overlay:
        s.fill = t.bg_elevated;
        // border_strong 角色由 rule_strong 承担（同一语义，不并存两个字段）。
        s.border = t.rule_strong;
        // 阴影强度只由亮暗决定（spec §9：亮 8%、暗 35%；暗面更深才有层次）。
        s.shadow_alpha = t.is_dark ? 0.35f : 0.08f;
        return s;
    case Elevation::Flat:
    default:
        s.fill = t.window_bg;
        return s;
    }
}

// 派生面色：选中淡底与进度轨只由 window_bg / accent / text_primary 决定，
// 避免五套预设与自定义主题各写一份而漂移。
void derive_surface_tokens(ThemeTokens& t)
{
    t.accent_soft = mix_rgb(t.window_bg, t.accent, 0.14f);
    t.track_bg = mix_rgb(t.window_bg, t.text_primary, 0.10f);
    // v7：命中底。混合比 0.34 + 固定 alpha 140 是算出来的，不是试出来的：
    // 五套预设下叠到 content_bg 后与页面的明度差最小的一组是 dark（≈23/255），
    // 其余 ≥ 29/255，都过 ≥20 的判据（test_theme_tokens 逐个预设校验）。
    t.hit_bg = mix_rgb(t.window_bg, t.accent, 0.34f);
    t.hit_bg.a = 140;
    // 选中态统一为淡底 + 2px accent 竖轨（竖轨由绘图层补，token 只给淡底）：
    // selection_bg 从“整块实色 accent”改为派生淡底，消除列表里的色块噪声。
    t.selection_bg = t.accent_soft;
    // v3：下陷块底与强边线也走派生，自定义主题自动正确（规范 §4.3）。
    t.surface_sunken = mix_rgb(t.window_bg, t.text_primary, 0.045f);
    t.rule_strong = mix_rgb(t.window_bg, t.text_primary, 0.16f);
    // 控件边界：对窗底 ≥3.0（WCAG 1.4.11）；预设随后用锁定值覆盖。
    t.border_control = t.text_primary;
    for (int i = 1; i <= 24; ++i) {
        ColorRGBA8 c = mix_rgb(t.window_bg, t.text_primary, static_cast<float>(i) / 24.0f);
        if (contrast_ratio(c, t.window_bg) >= 3.0f) { t.border_control = c; break; }
    }
    // v4：hover 底改**中性叠色**（向正文色混合），不再向 accent 混。
    // 旧口径 mix(bg, accent, 0.12) 在彩色主题（青/琥珀）下会把每一行都染上强调色，
    // 强调色只留给 selection_bg（选中）与 focus_ring（焦点）。
    t.hover_bg = mix_rgb(t.window_bg, t.text_primary, t.is_dark ? 0.08f : 0.05f);
    // 目录三级文字栈与发丝线（单源派生，五套预设走锁定值、自定义主题走 CR 夹紧）。
    derive_toc_tiers(t);
    // v4 别名（零调用点改动，五条线合完后再统一清理旧名）：
    //   抬升面 → find_popup_bg、强描边 → find_popup_border、焦点环 → find_popup_focus。
    t.find_popup_bg = t.bg_elevated;
    t.find_popup_border = t.rule_strong;
    t.find_popup_focus = t.focus_ring;
}

float luma(const ColorRGBA8& c)
{
    return 0.299f * static_cast<float>(c.r) + 0.587f * static_cast<float>(c.g) +
           0.114f * static_cast<float>(c.b);
}

ColorRGBA8 mix_rgb(const ColorRGBA8& a, const ColorRGBA8& b, float k, MixRounding rounding)
{
    const float kk = k < 0.0f ? 0.0f : (k > 1.0f ? 1.0f : k);
    auto ch = [kk, rounding](int x, int y) -> std::uint8_t {
        const float v = static_cast<float>(x) + (static_cast<float>(y) - static_cast<float>(x)) * kk;
        const float q = rounding == MixRounding::Truncate ? v : v + 0.5f;
        const float c = q < 0.0f ? 0.0f : (q > 255.0f ? 255.0f : q);
        return static_cast<std::uint8_t>(c);
    };
    return ColorRGBA8{ a.a, ch(a.r, b.r), ch(a.g, b.g), ch(a.b, b.b) };
}

float contrast_ratio(const ColorRGBA8& a, const ColorRGBA8& b)
{
    auto lin = [](std::uint8_t v) {
        const float s = static_cast<float>(v) / 255.0f;
        return s <= 0.04045f ? s / 12.92f : std::pow((s + 0.055f) / 1.055f, 2.4f);
    };
    auto rel = [&](const ColorRGBA8& c) {
        return 0.2126f * lin(c.r) + 0.7152f * lin(c.g) + 0.0722f * lin(c.b);
    };
    const float la = rel(a), lb = rel(b);
    const float hi = la > lb ? la : lb, lo = la > lb ? lb : la;
    return (hi + 0.05f) / (lo + 0.05f);
}

ColorRGBA8 derive_accent_hit(const ThemeTokens& t);   // 定义见下（命中字色反解）

// 目录三级文字栈 + 发丝线（决策表 C 组）：五套预设锁定值按 window_bg 识别，
// 自定义主题按 bg_row_active 的对比度二分夹紧——不允许「预设档色配自定义底」。
void derive_toc_tiers(ThemeTokens& t)
{
    struct TierSet {
        int bg_r, bg_g, bg_b, fg_r, fg_g, fg_b;
        ColorRGBA8 ink1, ink2, ink3, hair;
    };
    // 识别一套预设必须同时匹配 (window_bg, text_primary)：自定义暗色主题的 window_bg
    // 可能正好等于 Ink 预设的 #161719，只按底色匹配会把它当 Ink 用锁定值（实测 CR 1.13）。
    static const TierSet kLocked[5] = {
        { 255, 255, 255, 23, 23, 23, {255, 23, 23, 23}, {255, 62, 62, 62}, {255, 107, 107, 107}, {255, 195, 195, 195} },
        { 241, 233, 216, 59, 50, 38, {255, 55, 48, 36}, {255, 76, 69, 57}, {255, 99, 90, 78}, {255, 186, 177, 162} },
        { 22, 23, 25, 231, 228, 222, {255, 238, 235, 229}, {255, 210, 207, 201}, {255, 182, 178, 174}, {255, 64, 64, 65} },
        { 230, 234, 223, 39, 48, 42, {255, 44, 48, 36}, {255, 64, 68, 57}, {255, 86, 90, 78}, {255, 175, 179, 167} },
        { 0, 0, 0, 255, 255, 255, {255, 255, 255, 255}, {255, 213, 213, 213}, {255, 176, 176, 176}, {255, 54, 54, 54} },
    };
    for (const TierSet& k : kLocked) {
        if (t.window_bg.r == k.bg_r && t.window_bg.g == k.bg_g && t.window_bg.b == k.bg_b &&
            t.text_primary.r == k.fg_r && t.text_primary.g == k.fg_g && t.text_primary.b == k.fg_b) {
            t.ink_1 = k.ink1;
            t.ink_2 = k.ink2;
            t.ink_3 = k.ink3;
            t.rule_hairline = k.hair;
            t.accent_hit = derive_accent_hit(t);
            return;
        }
    }
    // 自定义主题：向 text_primary 逐级加深，直到对 bg_row_active 达标（T1 6.5 / T2 5.2 / T3 4.6）。
    auto clamp_to = [&](float want) -> ColorRGBA8 {
        ColorRGBA8 lo = t.window_bg, hi = t.text_primary, best = t.text_primary;
        for (int i = 0; i < 24; ++i) {
            const float k = static_cast<float>(i) / 23.0f;
            ColorRGBA8 c = mix_rgb(t.window_bg, t.text_primary, k);
            c.a = 255;
            if (contrast_ratio(c, t.bg_row_active) >= want) { best = c; break; }
            (void)lo; (void)hi;
        }
        return best;
    };
    t.ink_1 = clamp_to(6.5f);
    t.ink_2 = clamp_to(5.2f);
    t.ink_3 = clamp_to(4.6f);
    // 发丝线：自定义主题按「对 bg_row_active ≥1.17 且对 window_bg ≥1.72」取最小 k
    // （预设走锁定 hex；这里的余量比预设多 0.02，因为它是算出来的不是锁定的）。
    t.rule_hairline = mix_rgb(t.window_bg, t.text_primary, 0.26f);
    for (int i = 0; i < 40; ++i) {
        const float k = 0.05f + 0.015f * static_cast<float>(i);
        const ColorRGBA8 c = mix_rgb(t.window_bg, t.text_primary, k);
        if (contrast_ratio(c, t.bg_row_active) >= 1.17f && contrast_ratio(c, t.window_bg) >= 1.72f) {
            t.rule_hairline = c;
            break;
        }
    }
    t.accent_hit = derive_accent_hit(t);
}

// 命中文字色：k 用**反解**（solve CR(mix(accent,text_primary,k), accent_soft) ≥ 4.8），
// 不手挑常数——自定义主题自派 accent 时手挑值会静默破线（与发丝线 α 同型坑）。
ColorRGBA8 derive_accent_hit(const ThemeTokens& t)
{
    if (contrast_ratio(t.accent, t.accent_soft) >= 4.8f) return ColorRGBA8{ 255, t.accent.r, t.accent.g, t.accent.b };
    float lo = 0.0f, hi = 1.0f;
    for (int i = 0; i < 30; ++i) {
        const float mid = (lo + hi) / 2.0f;
        if (contrast_ratio(mix_rgb(t.accent, t.text_primary, mid), t.accent_soft) >= 4.8f) hi = mid;
        else lo = mid;
    }
    return mix_rgb(t.accent, t.text_primary, hi);
}

ColorRGBA8 blend_hit_over(const ColorRGBA8& base, const ThemeTokens& t)
{
    const int a = static_cast<int>(t.hit_bg.a);
    auto ch = [a](int x, int y) {
        return static_cast<std::uint8_t>((x * (255 - a) + y * a + 127) / 255);
    };
    return ColorRGBA8{ 255, ch(base.r, t.hit_bg.r), ch(base.g, t.hit_bg.g),
                       ch(base.b, t.hit_bg.b) };
}

float hit_mask_weight(float pixel_luma, float page_luma)
{
    // 以「页面底色到字色的距离」为尺子，不假设文字一定比底色暗：contrast 预设
    // 是黑底白字，dark 是深底浅字，light 是白底深字，三种方向都得成立。
    const float span = page_luma > 255.0f - page_luma ? page_luma : 255.0f - page_luma;
    const float scale = span < 1.0f ? 1.0f : span;
    const float d = pixel_luma > page_luma ? pixel_luma - page_luma : page_luma - pixel_luma;
    const float lo = scale * 0.15f, hi = scale * 0.40f;
    if (d <= lo) return 1.0f;
    if (d >= hi) return 0.0f;
    return 1.0f - (d - lo) / (hi - lo);
}

const ThemeTokens& current() { return state().tokens; }
int id() { return state().id; }

std::shared_ptr<const ThemeView> snapshot()
{
    return std::atomic_load_explicit(&state().view, std::memory_order_acquire);
}

// 阶段 E：当前主题是否深色（正文背景相对亮度 < 0.5）。夜间反色门控的唯一真源。
bool is_dark()
{
    return state().dark.load(std::memory_order_acquire);
}
const char* preset_name_key(int preset_id)
{
    switch (preset_id) {
    case SEPIA:    return "theme.sepia";
    case DARK:     return "theme.dark";
    case GREEN:    return "theme.green";
    case CONTRAST: return "theme.contrast";
    default:       return "theme.light";
    }
}

ThemeTokens preset_tokens(int preset_id)
{
    switch (preset_id)
    {
    case SEPIA:    return make_sepia();
    case GREEN:    return make_green();
    case CONTRAST: return make_contrast();
    case DARK:     return make_dark();
    default:       return make_light();
    }
}

bool apply(int preset_id)
{
    if (preset_id < LIGHT || preset_id > CONTRAST) return false;
    ThemeState& st = state();
    const bool changed = (preset_id != st.id);
    st.id = preset_id;
    switch (preset_id)
    {
    case SEPIA:    st.tokens = make_sepia();    break;
    case GREEN:    st.tokens = make_green();    break;
    case CONTRAST: st.tokens = make_contrast(); break;
    case DARK:     st.tokens = make_dark();     break;
    default:       st.tokens = make_light();    break;
    }
    derive_surface_tokens(st.tokens);
    publish();
    // 纯 token 刷新：不写 g_cfg。夜间标志/背景色镜像由 App 层 app_theme 统一回写
    // （其夜判口径与本处 content_bg 亮度一致，见 app_theme::night_of）。
    return changed;
}

bool apply_custom(const ThemeTokens& tokens)
{
    ThemeState& st = state();
    st.tokens = tokens;
    derive_surface_tokens(st.tokens);
    st.id = -1;   // 自定义：不属于五预设；id() 返回 -1
    publish();
    // 纯 token 刷新：不写 g_cfg；配置镜像由 App 层 app_theme::apply_custom 回写。
    return true;
}

} // namespace theme
