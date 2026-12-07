#include "Theme.h"
#include "../App/AppSettings.h"
// 注：不再 include Constants.h——本 TU 只用其中的 g_cfg 声明（原经 Constants.h:
// 177 传递），而 Constants.h 无条件引入 Windows.h/CommCtrl.h/mmsystem.h
// （批13 失败清单），是 Linux 编译的唯一障碍。g_cfg 在此显式 extern（与
// main.cpp / ui/wx_main.cpp / ui/wx_main_linux.cpp 的定义配对），Win32 消息
// 协议符号本 TU 一概未用，Windows 下行为零变化。
extern AppSettings g_cfg;

// C2 主题系统实现。五套预设覆盖报告 05 的 token 清单；
// g_cfg.background_color / night_mode 同步更新以兼容既有渲染路径。

namespace theme {

namespace {

// B1：8bit token 构造（A,R,G,B 序，不依赖 Win32 RGB 宏）
inline ColorRGBA8 rgb(int r, int g, int b)
{
    return ColorRGBA8{ 255,
        static_cast<std::uint8_t>(r), static_cast<std::uint8_t>(g), static_cast<std::uint8_t>(b) };
}

ThemeTokens make_light() {
    return ThemeTokens{
        rgb(250, 250, 250),   // window_bg
        rgb(32, 32, 32),      // text_primary
        rgb(110, 110, 110),   // text_secondary
        rgb(238, 165, 102),   // accent (#eea566)
        rgb(224, 224, 224),   // border
        rgb(240, 240, 240),   // hover_bg
        rgb(238, 165, 102),   // selection_bg
        rgb(255, 255, 255),   // find_popup_bg
        rgb(224, 224, 224),   // find_popup_border
        rgb(238, 165, 102),   // find_popup_focus
        rgb(242, 242, 242),   // status_bg
        Color4F{ 1.f, 1.f, 1.f, 1.f },   // content_bg 白
    };
}

ThemeTokens make_sepia() {
    return ThemeTokens{
        rgb(246, 243, 233),
        rgb(70, 60, 42),
        rgb(140, 128, 108),
        rgb(191, 144, 80),
        rgb(228, 220, 205),
        rgb(238, 232, 218),
        rgb(222, 198, 160),
        rgb(246, 243, 233),
        rgb(228, 220, 205),
        rgb(191, 144, 80),
        rgb(238, 232, 218),   // status_bg
        Color4F{ 246.f / 255.f, 243.f / 255.f, 233.f / 255.f, 1.f },
    };
}

ThemeTokens make_dark() {
    return ThemeTokens{
        rgb(30, 30, 30),      // #1e1e1e
        rgb(220, 220, 220),
        rgb(140, 140, 140),
        rgb(238, 165, 102),
        rgb(64, 64, 64),
        rgb(48, 48, 48),
        rgb(90, 70, 46),
        rgb(42, 42, 42),
        rgb(64, 64, 64),
        rgb(238, 165, 102),
        rgb(38, 38, 38),      // status_bg
        Color4F{ 0.118f, 0.118f, 0.118f, 1.f },
    };
}

ThemeTokens make_green() {
    return ThemeTokens{
        rgb(206, 222, 200),   // 豆沙绿
        rgb(40, 56, 44),
        rgb(110, 126, 110),
        rgb(170, 120, 70),
        rgb(184, 200, 182),
        rgb(216, 230, 212),
        rgb(180, 205, 178),
        rgb(206, 222, 200),
        rgb(184, 200, 182),
        rgb(170, 120, 70),
        rgb(196, 214, 192),   // status_bg
        Color4F{ 206.f / 255.f, 222.f / 255.f, 200.f / 255.f, 1.f },
    };
}

ThemeTokens make_contrast() {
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
    };
}

ThemeTokens s_tokens = [] {
    ThemeTokens t = make_light();
    derive_surface_tokens(t);
    return t;
}();
int s_id = LIGHT;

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
}

const ThemeTokens& current() { return s_tokens; }
int id() { return s_id; }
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

    switch (preset_id) {
    case SEPIA:    s_tokens = make_sepia();    break;
    case GREEN:    s_tokens = make_green();    break;
    case CONTRAST: s_tokens = make_contrast(); break;
    case DARK:     s_tokens = make_dark();     break;
    default:       s_tokens = make_light();    break;
    }
    derive_surface_tokens(s_tokens);

    // 与既有设置路径同步：night_mode 作为深色主题的旧别名。按正文背景相对亮度
    // 推断（与 apply_custom 同口径），使 CONTRAST 等深底浅字预设同样启用
    // 夜间颜色重映射，避免“黑底黑字”不可读。
    if (g_cfg.theme_id != preset_id) g_cfg.theme_id = preset_id;
    const float lum = 0.299f * s_tokens.content_bg.r + 0.587f * s_tokens.content_bg.g +
                      0.114f * s_tokens.content_bg.b;
    g_cfg.night_mode = (lum < 0.5f) ? 1 : 0;
    g_cfg.background_color = Color4F(s_tokens.content_bg.r, s_tokens.content_bg.g,
        s_tokens.content_bg.b, s_tokens.content_bg.a);
    return changed;
}

bool apply_custom(const ThemeTokens& tokens)
{
    s_tokens = tokens;
    derive_surface_tokens(s_tokens);
    s_id = -1;   // 自定义：不属于五预设；id() 返回 -1，不回写 g_cfg.theme_id
    g_cfg.background_color = tokens.content_bg;
    // 按背景相对亮度推断 night_mode（深色背景 → 1），兼容渲染层旧夜间重映射。
    const float lum = 0.299f * tokens.content_bg.r + 0.587f * tokens.content_bg.g +
                      0.114f * tokens.content_bg.b;
    g_cfg.night_mode = (lum < 0.5f) ? 1 : 0;
    return true;
}

} // namespace theme
