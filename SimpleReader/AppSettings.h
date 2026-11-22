#pragma once

#include <string>
#include <map>
#include <vector>
#include <cstdint>
#ifdef _WIN32
#define NOMINMAX
#include <Windows.h>
#include <gdiplus.h>
#include <windef.h>
#include <d2d1.h>
#else
// Linux/macOS：wx 壳只使用 AppSettings 的标量/字符串字段，颜色字段用轻量
// 替身占位，避免把 GDI+/D2D1 带进跨平台构建。theme::current() 才是 Linux
// 渲染的实际颜色来源。
namespace Gdiplus {
struct Color {
    unsigned char a = 0, r = 0, g = 0, b = 0;
    Color() = default;
    Color(unsigned char A, unsigned char R, unsigned char G, unsigned char B)
        : a(A), r(R), g(G), b(B) {}
};
}
using COLORREF = unsigned int;
namespace D2D1 {
struct ColorF {
    float r = 0.0f, g = 0.0f, b = 0.0f, a = 1.0f;
    ColorF() = default;
    ColorF(float R, float G, float B, float A = 1.0f) : r(R), g(G), b(B), a(A) {}
};
}
#endif

// S-1 阶段 1：快照多标签的单条会话。book_path 为宽路径（中文路径安全）；
// spine_id = 当前章（0 基）；offset_ratio = 章内滚动比例 (0..1)；
// last_active_us = 最近激活的 Unix 微秒时间戳（启动恢复据此选最近者）。
struct TabSession {
    std::wstring book_path;
    int          spine_id = 0;
    float        offset_ratio = 0.0f;
    int64_t      last_active_us = 0;
};

struct AppSettings {
    bool enableCSS = true;   // 默认启用 css
    bool enableJS = false;   // 默认禁用 JS
    bool enableEPUBFonts = true;
    bool enableGlobalCSS = true;
    bool enableScrollAnimation = false;

    bool enableHoverPreview = true;
    bool enableClickPreview = true;
    bool enableCustomFont = false;
    bool enableFontRealtimePreview = true;
    bool displayTOC = true;
    bool displayStatusBar = true;
    bool displayMenuBar = true;
    bool displayScrollBar = true;
    bool displayToolbar = true;
    bool displayFrameRate = true;


    int record_update_interval_ms = 1000;
    int record_flush_interval_ms = 10 * 1000;
    int tooltip_delay_ms = 300;
    int update_interval_ms = 20;
    int scroll_update_interval_ms = 16;

    int font_size = 16;
    float line_height = 1.5f; //倍数
    int document_width = 600;

    // P1 分页模式：0=连续滚动，1=分页（A4 等页型，整页适配窗口）
    int page_mode = 0;
    int ui_lang = 0;            // 界面语言：0=跟随系统, 1=简体中文, 2=English
    int page_preset = 0;        // 0=A4 竖版, 1=Letter 竖版, 2=自定义
    int page_w_mm = 210;
    int page_h_mm = 297;
    int page_margin_mm = 20;

    static int mm_to_px(int mm) { return (int)(mm * 96.0 / 25.4 + 0.5); }
    int page_phys_w()  const { return mm_to_px(page_preset == 1 ? 216 : page_w_mm); }
    int page_phys_h()  const { return mm_to_px(page_preset == 1 ? 279 : page_h_mm); }
    int page_margin()  const { return mm_to_px(page_margin_mm); }
    int page_content_w() const { return page_phys_w() - 2 * page_margin(); }
    int page_content_h() const { return page_phys_h() - 2 * page_margin(); }

    int default_font_size = 16;
    float default_line_height = 1.5;
    int default_document_width = 600;   // 与 document_width 初始值一致，否则"重置宽度"会跳到 800
    std::string font_name = "Georgia";
    float zoom_factor = 1.0f;

    std::string default_font_name = "Microsoft YaHei";

    std::wstring temp_dir = L"SimpleReaderTemp";

    int tooltip_width = 500;
    std::string appName = "Simple Reader";
    int split_space_height = 300; // 单位:px
    std::string default_serif = "Georgia";
    std::string default_sans_serif = "Verdana";
    std::string default_monospace = "Consolas";



    // 1) GDI+ 颜色（A=255 不透明）
    Gdiplus::Color scrollbar_slider_color{ 255, 238, 165, 102 };
    Gdiplus::Color scrollbar_dot_color_highlight{ 255, 238, 165, 102 };
    Gdiplus::Color scrollbar_dot_color{ 209, 202, 197, 80 };
#ifdef _WIN32
    COLORREF highlight_color_cr = RGB(238, 165, 102);  // #eea566
    COLORREF hover_color_cr = RGB(240, 240, 240);
#else
    COLORREF highlight_color_cr = 0x0066A5EEu;
    COLORREF hover_color_cr = 0x00F0F0F0u;
#endif
    // 2) D2D1 颜色（保持原透明度 0.4，可按需改）
    D2D1::ColorF highlight_color_d2d{
        238.0f / 255.0f,  // R
        165.0f / 255.0f,  // G
        102.0f / 255.0f,  // B
        0.4f              // A
    };

    D2D1::ColorF default_background_color{
        255.0f / 255.0f,  // R
        255.0f / 255.0f,  // G
        255.0f / 255.0f,  // B
        1.0f              // A
    };
    D2D1::ColorF background_color{
    255.0f / 255.0f,  // R
    255.0f / 255.0f,  // G
    255.0f / 255.0f,  // B
    1.0f              // A
    };

    // 显示主题：0 白天 / 1 夜间
    int night_mode = 0;

    // D7 排版参数（经全局 CSS 注入；0=关闭）
    int paragraph_spacing_px = 0;    // 段间距
    float first_line_indent_em = 0;  // 首行缩进（em）
    bool text_align_justify = false; // 两端对齐

    // M4 正文覆盖：书内 CSS 的 pt 字号 / !important 字体不得改写用户设置
    bool body_font_override = false;         // 字号覆盖（[typography] body_font_override）
    bool body_font_family_override = false;  // 字体覆盖（[typography] body_font_family_override）

    // D6 自动滚屏：0=关，>0 = 恒速（像素/秒）
    int autoscroll_px = 0;

    // F2.4 状态栏信息位逐项显隐：INI [statusbar] 段（键=项名，见 Constants.h
    // kStatusItems 的 ini_key；值 0/1）。无记录的键 = 显示（默认全 1 = 现集合）。
    std::map<std::wstring, int> statusbar_items;
    bool status_item_visible(const wchar_t* key) const
    {
        if (!key) return true;                    // 清单外窗格（如历史遗留 HOVER_FONT）恒显示
        const auto it = statusbar_items.find(key);
        return it == statusbar_items.end() || it->second != 0;
    }

    // C2：主题（0=light/1=sepia/2=dark/3=green/4=contrast；night_mode 为 dark 旧别名）
    int theme_id = 0;

    // S-1 阶段 1：标签集合（[tabs] 段持久化）。元素顺序即标签栏顺序；
    // 启动恢复时按 last_active_us 最大者作为激活标签。
    std::vector<TabSession> tabs;

    // C1：窗口位置记忆（-1 = 未记录；壳层退出前经 save_window_rect 写入）
    int win_x = -1;
    int win_y = -1;
    int win_w = -1;
    int win_h = -1;
    bool win_maximized = false;
    void save_window_rect(int x, int y, int w, int h, bool maximized) {
        win_x = x; win_y = y; win_w = w; win_h = h; win_maximized = maximized;
    }

    // 漫画阅读（页面族：DjVu/CBZ）
    bool comic_rtl = false;        // 右开（日漫方向）：翻页顺序反转
    bool comic_fit_width = true;   // 适宽（页面显示用）

    // 全局设置持久化：settings.toml（toml++；旧 settings.ini 迁移后改名 settings.ini.bak）
    // 路径：Windows %APPDATA%\SimpleReader，Linux $XDG_CONFIG_HOME|~/.config/SimpleReader；
    //       SR_SETTINGS_DIR 环境变量可覆盖（测试/便携部署用）。
    void load_global();
    void save_global();

};

