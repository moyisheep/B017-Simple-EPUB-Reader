#include "Theme.h"

#include <atomic>

// C2 主题系统实现。五套预设覆盖报告 05 的 token 清单。
// 阶段 B 分层解耦：本 TU 只做纯 token 派生（s_tokens / s_id），不再依赖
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

ThemeTokens make_light() {
    // 纯白：白色主面 + 石墨墨色。期刊式层级靠字号/留白/1px 细线建立，
    // accent 用中性石墨（非彩色），只做进度/选中/焦点；与多数白底书页无缝衔接。
    return ThemeTokens{
        rgb(255, 255, 255),   // window_bg  #FFFFFF
        rgb(24, 24, 24),      // text_primary #181818
        rgb(89, 89, 89),      // text_secondary #595959（对白底 7.00:1）
        rgb(60, 60, 60),      // accent #3C3C3C（石墨，中性）
        rgb(229, 229, 229),   // border #E5E5E5
        rgb(246, 246, 246),   // hover_bg #F6F6F6
        rgb(232, 232, 232),   // selection_bg（selection 由派生覆盖）
        rgb(255, 255, 255),   // find_popup_bg #FFFFFF
        rgb(222, 222, 222),   // find_popup_border #DEDEDE
        rgb(60, 60, 60),      // find_popup_focus
        rgb(250, 250, 250),   // status_bg #FAFAFA
        Color4F{ 1.f, 1.f, 1.f, 1.f },   // content_bg #FFFFFF
        rgb(117, 117, 117),   // text_muted #757575（对白底 4.61:1，仅微型）
        ColorRGBA8{},         // rule_strong（派生）
        ColorRGBA8{},         // surface_sunken（派生）
        rgb(163, 51, 39),     // danger #A33327
        rgb(122, 84, 16),     // warning #7A5410
        rgb(44, 99, 64),      // success #2C6340
    };
}

ThemeTokens make_sepia() {
    // 羊皮纸：保留暖调身份，强调色用焦糖褐，保证 5:1 以上对比。
    return ThemeTokens{
        rgb(241, 233, 216),   // window_bg #F1E9D8
        rgb(59, 50, 38),      // text_primary #3B3226
        rgb(122, 108, 85),    // text_secondary #7A6C55（4.6:1）
        rgb(140, 90, 36),     // accent #8C5A24（5.2:1）
        rgb(222, 211, 188),   // border #DED3BC
        rgb(235, 226, 206),   // hover_bg #EBE2CE
        rgb(232, 220, 196),   // selection_bg
        rgb(247, 241, 227),   // find_popup_bg
        rgb(216, 203, 176),   // find_popup_border
        rgb(140, 90, 36),     // find_popup_focus
        rgb(234, 225, 204),   // status_bg #EAE1CC
        Color4F{ 247.f / 255.f, 241.f / 255.f, 227.f / 255.f, 1.f },   // content_bg
        rgb(138, 125, 102),   // text_muted（羊皮纸的第三级）
        ColorRGBA8{},         // rule_strong（派生）
        ColorRGBA8{},         // surface_sunken（派生）
        rgb(158, 47, 34),     // danger
        rgb(122, 84, 16),     // warning
        rgb(44, 99, 64),      // success
    };
}

ThemeTokens make_dark() {
    // 墨夜：非纯黑的中性深灰 + 古铜强调，夜间阅读不刺眼。
    return ThemeTokens{
        rgb(22, 23, 25),      // window_bg #161719
        rgb(231, 228, 222),   // text_primary #E7E4DE
        rgb(183, 178, 168),   // text_secondary #B7B2A8（对 #161719 8.50:1）
        rgb(201, 160, 99),    // accent #C9A063（7.0:1）
        rgb(43, 44, 48),      // border #2B2C30
        rgb(35, 36, 39),      // hover_bg #232427
        rgb(56, 48, 36),      // selection_bg
        rgb(30, 31, 34),      // find_popup_bg #1E1F22
        rgb(57, 58, 63),      // find_popup_border #393A3F
        rgb(201, 160, 99),    // find_popup_focus
        rgb(26, 27, 29),      // status_bg #1A1B1D
        Color4F{ 28.f / 255.f, 29.f / 255.f, 32.f / 255.f, 1.f },      // content_bg #1C1D20
        rgb(140, 135, 126),   // text_muted #8C877E
        ColorRGBA8{},         // rule_strong（派生）
        ColorRGBA8{},         // surface_sunken（派生）
        rgb(224, 147, 138),   // danger #E0938A（7.44:1）
        rgb(214, 168, 94),    // warning #D6A85E
        rgb(134, 188, 150),   // success #86BC96
    };
}

ThemeTokens make_green() {
    // 豆沙绿：保留抹茶底身份，强调色改苔绿，避免旧棕色发灰。
    return ThemeTokens{
        rgb(230, 234, 223),   // window_bg #E6EADF
        rgb(39, 48, 42),      // text_primary #27302A
        rgb(92, 107, 92),     // text_secondary #5C6B5C（5.0:1）
        rgb(79, 94, 58),      // accent #4F5E3A（6.1:1）
        rgb(207, 216, 197),   // border #CFD8C5
        rgb(224, 230, 216),   // hover_bg #E0E6D8
        rgb(217, 224, 207),   // selection_bg
        rgb(237, 240, 230),   // find_popup_bg #EDF0E6
        rgb(198, 208, 187),   // find_popup_border #C6D0BB
        rgb(79, 94, 58),      // find_popup_focus
        rgb(223, 229, 215),   // status_bg #DFE5D7
        Color4F{ 237.f / 255.f, 240.f / 255.f, 230.f / 255.f, 1.f },   // content_bg
        rgb(110, 124, 110),   // text_muted
        ColorRGBA8{},         // rule_strong（派生）
        ColorRGBA8{},         // surface_sunken（派生）
        rgb(150, 48, 31),     // danger
        rgb(110, 76, 14),     // warning
        rgb(53, 102, 63),     // success
    };
}

ThemeTokens make_contrast() {
    // 高对比度：无障碍规范保留纯黑/白/黄，不做审美弱化。
    return ThemeTokens{
        rgb(0, 0, 0),
        rgb(255, 255, 255),
        rgb(200, 200, 200),
        rgb(255, 200, 0),
        rgb(120, 120, 120),
        rgb(40, 40, 40),
        rgb(120, 90, 20),
        rgb(0, 0, 0),
        rgb(192, 192, 192),
        rgb(255, 200, 0),
        rgb(20, 20, 20),      // status_bg
        Color4F{ 0.f, 0.f, 0.f, 1.f },
        rgb(89, 89, 89),      // text_muted
        ColorRGBA8{},         // rule_strong（派生）
        ColorRGBA8{},         // surface_sunken（派生）
        rgb(163, 51, 39),     // danger
        rgb(122, 84, 16),     // warning
        rgb(44, 99, 64),      // success
    };
}

ThemeTokens s_tokens = [] {
    ThemeTokens t = make_light();
    derive_surface_tokens(t);
    return t;
}();
int s_id = LIGHT;

bool tokens_dark(const ThemeTokens& t)
{
    const auto& bg = t.content_bg;
    return 0.299f * bg.r + 0.587f * bg.g + 0.114f * bg.b < 0.5f;
}

// 已发布视图：UI 线程写、任意线程读。s_view 走 shared_ptr 原子操作给出
// 一致的 token+夜间标志；s_dark 是给绘制热路径的廉价原子读（两处同时更新，
// 单独使用各自自洽，不会被撕裂）。
std::shared_ptr<const ThemeView> s_view =
    std::make_shared<const ThemeView>(ThemeView{ s_tokens, tokens_dark(s_tokens) });
std::atomic<bool> s_dark{ tokens_dark(s_tokens) };

void publish()
{
    auto v = std::make_shared<const ThemeView>(ThemeView{ s_tokens, tokens_dark(s_tokens) });
    const bool dark = v->dark;
    std::atomic_store_explicit(&s_view, std::move(v), std::memory_order_release);
    s_dark.store(dark, std::memory_order_release);
}

} // anonymous namespace

// 派生面色：选中淡底与进度轨只由 window_bg / accent / text_primary 决定，
// 避免五套预设与自定义主题各写一份而漂移。
void derive_surface_tokens(ThemeTokens& t)
{
    auto mix = [](const ColorRGBA8& a, const ColorRGBA8& b, float k) -> ColorRGBA8 {
        auto ch = [k](int x, int y) -> std::uint8_t {
            const float v = static_cast<float>(x) + (static_cast<float>(y) - static_cast<float>(x)) * k;
            return static_cast<std::uint8_t>(v < 0.0f ? 0.0f : (v > 255.0f ? 255.0f : v + 0.5f));
        };
        return ColorRGBA8{ a.a, ch(a.r, b.r), ch(a.g, b.g), ch(a.b, b.b) };
    };
    t.accent_soft = mix(t.window_bg, t.accent, 0.14f);
    t.track_bg = mix(t.window_bg, t.text_primary, 0.10f);
    // 选中态统一为淡底 + 2px accent 竖轨（竖轨由绘图层补，token 只给淡底）：
    // selection_bg 从“整块实色 accent”改为派生淡底，消除列表里的色块噪声。
    t.selection_bg = t.accent_soft;
    // v3：下陷块底与强边线也走派生，自定义主题自动正确（规范 §4.3）。
    t.surface_sunken = mix(t.window_bg, t.text_primary, 0.045f);
    t.rule_strong = mix(t.window_bg, t.text_primary, 0.16f);
}

const ThemeTokens& current() { return s_tokens; }
int id() { return s_id; }

std::shared_ptr<const ThemeView> snapshot()
{
    return std::atomic_load_explicit(&s_view, std::memory_order_acquire);
}

// 阶段 E：当前主题是否深色（正文背景相对亮度 < 0.5）。夜间反色门控的唯一真源。
bool is_dark()
{
    return s_dark.load(std::memory_order_acquire);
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

bool apply(int preset_id)
{
    if (preset_id < LIGHT || preset_id > CONTRAST) return false;
    const bool changed = (preset_id != s_id);
    s_id = preset_id;
    switch (preset_id)
    {
    case SEPIA:    s_tokens = make_sepia();    break;
    case GREEN:    s_tokens = make_green();    break;
    case CONTRAST: s_tokens = make_contrast(); break;
    case DARK:     s_tokens = make_dark();     break;
    default:       s_tokens = make_light();    break;
    }
    derive_surface_tokens(s_tokens);
    publish();
    // 纯 token 刷新：不写 g_cfg。夜间标志/背景色镜像由 App 层 app_theme 统一回写
    // （其夜判口径与本处 content_bg 亮度一致，见 app_theme::night_of）。
    return changed;
}

bool apply_custom(const ThemeTokens& tokens)
{
    s_tokens = tokens;
    derive_surface_tokens(s_tokens);
    s_id = -1;   // 自定义：不属于五预设；id() 返回 -1
    publish();
    // 纯 token 刷新：不写 g_cfg；配置镜像由 App 层 app_theme::apply_custom 回写。
    return true;
}

} // namespace theme
