#pragma once

#include <string>
#define NOMINMAX
#include <Windows.h>
#include <gdiplus.h>
#include <windef.h>

#include <d2d1.h>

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
    int default_document_width = 800;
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
    COLORREF highlight_color_cr = RGB(238, 165, 102);  // #eea566
    COLORREF hover_color_cr = RGB(240, 240, 240);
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

    // C2：主题（0=light/1=sepia/2=dark/3=green/4=contrast；night_mode 为 dark 旧别名）
    int theme_id = 0;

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

    // 全局设置持久化：%APPDATA%\SimpleReader\settings.ini
    void load_global();
    void save_global();

};

