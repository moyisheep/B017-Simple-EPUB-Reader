#include "Theme.h"
#include "AppSettings.h"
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

ThemeTokens make_light() {
    return ThemeTokens{
        RGB(250, 250, 250),   // window_bg
        RGB(32, 32, 32),      // text_primary
        RGB(110, 110, 110),   // text_secondary
        RGB(238, 165, 102),   // accent (#eea566)
        RGB(224, 224, 224),   // border
        RGB(240, 240, 240),   // hover_bg
        RGB(238, 165, 102),   // selection_bg
        RGB(235, 235, 235),   // scrollbar_track
        RGB(209, 202, 197),   // scrollbar_dot
        RGB(238, 165, 102),   // scrollbar_active
        D2D1_COLOR_F{ 1.f, 1.f, 1.f, 1.f },   // content_bg 白
    };
}

ThemeTokens make_sepia() {
    return ThemeTokens{
        RGB(246, 243, 233),
        RGB(70, 60, 42),
        RGB(140, 128, 108),
        RGB(191, 144, 80),
        RGB(228, 220, 205),
        RGB(238, 232, 218),
        RGB(222, 198, 160),
        RGB(238, 233, 222),
        RGB(205, 196, 178),
        RGB(191, 144, 80),
        D2D1_COLOR_F{ 246.f / 255.f, 243.f / 255.f, 233.f / 255.f, 1.f },
    };
}

ThemeTokens make_dark() {
    return ThemeTokens{
        RGB(30, 30, 30),      // #1e1e1e
        RGB(220, 220, 220),
        RGB(140, 140, 140),
        RGB(238, 165, 102),
        RGB(64, 64, 64),
        RGB(48, 48, 48),
        RGB(90, 70, 46),
        RGB(38, 38, 38),
        RGB(80, 80, 80),
        RGB(238, 165, 102),
        D2D1_COLOR_F{ 0.118f, 0.118f, 0.118f, 1.f },
    };
}

ThemeTokens make_green() {
    return ThemeTokens{
        RGB(206, 222, 200),   // 豆沙绿
        RGB(40, 56, 44),
        RGB(110, 126, 110),
        RGB(170, 120, 70),
        RGB(184, 200, 182),
        RGB(216, 230, 212),
        RGB(180, 205, 178),
        RGB(198, 214, 196),
        RGB(150, 170, 150),
        RGB(170, 120, 70),
        D2D1_COLOR_F{ 206.f / 255.f, 222.f / 255.f, 200.f / 255.f, 1.f },
    };
}

ThemeTokens make_contrast() {
    return ThemeTokens{
        RGB(0, 0, 0),
        RGB(255, 255, 255),
        RGB(200, 200, 200),
        RGB(255, 200, 0),
        RGB(120, 120, 120),
        RGB(40, 40, 40),
        RGB(120, 90, 20),
        RGB(20, 20, 20),
        RGB(160, 160, 160),
        RGB(255, 200, 0),
        D2D1_COLOR_F{ 0.f, 0.f, 0.f, 1.f },
    };
}

ThemeTokens s_tokens = make_light();
int s_id = LIGHT;

} // anonymous namespace

const ThemeTokens& current() { return s_tokens; }
int id() { return s_id; }

const wchar_t* preset_name_key(int preset_id)
{
    switch (preset_id) {
    case SEPIA:    return L"theme.sepia";
    case DARK:     return L"theme.dark";
    case GREEN:    return L"theme.green";
    case CONTRAST: return L"theme.contrast";
    default:       return L"theme.light";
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

    // 与既有设置路径同步：night_mode 作为 dark 的旧别名；
    // background_color 跟随主题正文色（apply_night_mode/渲染直接读它）
    if (g_cfg.theme_id != preset_id) g_cfg.theme_id = preset_id;
    g_cfg.night_mode = (preset_id == DARK) ? 1 : 0;
    g_cfg.background_color = D2D1::ColorF(s_tokens.content_bg.r, s_tokens.content_bg.g,
        s_tokens.content_bg.b, s_tokens.content_bg.a);
    return changed;
}

} // namespace theme
