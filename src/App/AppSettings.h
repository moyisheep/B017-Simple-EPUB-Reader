#pragma once

#include <string>
#include <map>
#include <vector>
#include <cstdint>

// E5 可移植颜色：
//   Color4F    —— 正文/背景等渲染色（r,g,b,a ∈ 0..1）；
//   ColorRGBA8 —— 滚动条等 8bit 色（A,R,G,B 序），消费方在使用处转换为
//                 中性 UI 类型（如 wxColor）。
struct Color4F {
    float r = 0.0f, g = 0.0f, b = 0.0f, a = 1.0f;
    Color4F() = default;
    Color4F(float R, float G, float B, float A = 1.0f) : r(R), g(G), b(B), a(A) {}
};
struct ColorRGBA8 {
    uint8_t a = 0, r = 0, g = 0, b = 0;
    ColorRGBA8() = default;
    ColorRGBA8(uint8_t A, uint8_t R, uint8_t G, uint8_t B) : a(A), r(R), g(G), b(B) {}
};

// S-1 阶段 1：快照多标签的单条会话。book_path 为 UTF-8 窄路径（中文路径安全）；
// spine_id = 当前章（0 基）；offset_ratio = 章内滚动比例 (0..1)；
// last_active_us = 最近激活的 Unix 微秒时间戳（启动恢复据此选最近者）。
struct TabSession {
    std::string  book_path;
    int          spine_id = 0;
    float        offset_ratio = 0.0f;
    int64_t      last_active_us = 0;
};

// 旧 Settings.db（v1 记录库）九开关只读快照。
// 迁移链路：启动时由宿主从旧库只读读出 → AppSettings::mergeLegacySettings
// 并入 settings.toml（仅补缺省键，已显式存在的值不动）；旧库改名 .bak 留档。
struct LegacySettingsV1 {
    bool enableEPUBFonts = true;
    bool enableScrollAnimation = false;
    bool enableHoverPreview = true;
    bool enableClickPreview = true;
    bool enableFontRealtimePreview = true;
    bool displayTOC = true;
    bool displayStatusBar = true;
    bool displayScrollBar = true;
    bool displayFrameRate = true;
};

struct AppSettings {
    bool enableCSS = true;   // 默认启用 css
    bool enableJS = false;   // 默认禁用 JS
    // 公式渲染：static=自有子集栅格化位图兜底（默认，可用路径）；
    // live=KaTeX HTML 实时排版（遗留路径，待真实排版引擎，当前未通）。
    std::string math_render = "static";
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
    bool displayFrameRate = true;


    int record_update_interval_ms = 1000;
    int record_flush_interval_ms = 30 * 1000;   // R2：drain 落盘周期（30s 一档）
    int tooltip_delay_ms = 300;
    // 悬浮提示按需显隐：true（默认）= 仅按住 Ctrl 且鼠标悬停时显示浮层；
    // false = 保留旧行为（悬停 delay 后即显示）。状态栏完整字段查看同走此开关。
    bool tooltipCtrlHover = true;
    int update_interval_ms = 20;
    int scroll_update_interval_ms = 16;

    int font_size = 16;
    float line_height = 1.5f; //倍数
    int document_width = 600;
    // 版心宽度模式：0=跟随窗口（layout_w=可用宽，随 resize 重排）；
    // 1=固定宽度（layout_w=document_width，窗口内水平居中）。
    int width_mode = 1;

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

    std::string temp_dir = "SimpleReaderTemp";

    // E4：快捷键自定义（settings.toml [keys]：动作名 → 手势串，如 "Ctrl+Shift+T"；
    // 多手势 ';' 分隔；空串=禁用该项。动作名清单见 wx_shell kAccelDefs）
    std::map<std::string, std::string> keys;

    int tooltip_width = 500;
    std::string appName = "Simple Reader";
    int split_space_height = 300; // 单位:px
    std::string default_serif = "Georgia";
    std::string default_sans_serif = "Verdana";
    std::string default_monospace = "Consolas";

    // B1：目录高亮/悬停底色收口为可移植 ColorRGBA8（A,R,G,B 序）；
    // 消费点在使用处转中性 UI 类型。
    ColorRGBA8 highlight_color{ 255, 238, 165, 102 };  // #eea566
    ColorRGBA8 hover_color{ 255, 240, 240, 240 };
    // 2) 正文/背景渲染色（r,g,b,a ∈ 0..1）
    Color4F default_background_color{ 1.0f, 1.0f, 1.0f, 1.0f };  // 白
    Color4F background_color{ 1.0f, 1.0f, 1.0f, 1.0f };          // 白

    // N3：自定义阅读页背景图（[background] 段；空路径 = 无图，纯色 background_color 路径不变）。
    std::string bg_image_path;
    // 背景图显示模式：0=平铺（原始尺寸 repeat），1=拉伸（填满视口），2=居中（原始尺寸居中）。
    int bg_image_mode = 0;
    // 背景图压暗系数 0..1：图上叠加深色遮罩的不透明度，默认 0.6 保证正文可读；
    // 夜间模式开启时宿主再叠加 0.25 压暗（背景在文档层之下，夜间重映射只作用内容色）。
    float bg_image_dim = 0.6f;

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
    std::map<std::string, int> statusbar_items;
    bool status_item_visible(const char* key) const
    {
        if (!key) return true;                    // 清单外窗格（如历史遗留 HOVER_FONT）恒显示
        const auto it = statusbar_items.find(key);
        return it == statusbar_items.end() || it->second != 0;
    }

    // C2：主题（0=light/1=sepia/2=dark/3=green/4=contrast；night_mode 为 dark 旧别名）
    int theme_id = 0;

    // F7：主题模式（[theme] mode）：0=手动预设（theme_id）；1=跟随 Windows 深浅色；
    // 2=自定义三色（custom_bg/fg/accent，hex）。auto 模式轮询系统外观并切换预设。
    int theme_mode = 0;
    std::string custom_bg;      // 自定义背景色 #rrggbb（空=未设置）
    std::string custom_fg;      // 自定义前景（正文/主文字）色
    std::string custom_accent;  // 自定义强调色

    // F14：每日/每周阅读目标（秒；0 = 未设置/关闭），[goals] 段持久化。
    int goal_daily_sec = 0;
    int goal_weekly_sec = 0;

    // F12：最近打开 MRU（[mru] 段，按最近在前；容量 mru_max 条）。
    std::vector<std::string> mru;
    int mru_max = 10;
    // F12：文件夹扫描导入后登记的书架路径（[shelf] 段，去重保序）。
    std::vector<std::string> shelf_paths;

    // S-1 阶段 1：标签集合（[tabs] 段持久化）。元素顺序即标签栏顺序；
    // 启动恢复时按 last_active_us 最大者作为激活标签。
    std::vector<TabSession> tabs;

    // A2：[toc_state] 按书记忆目录树展开节点。
    // 键 = 书路径的 FNV-1a64 十六进制串；值 = 展开节点的稳定 id 列表
    // （np.href 优先，缺则用 label）。切书/退出时由宿主一次性冲刷。
    std::map<std::string, std::vector<std::string>> toc_state;

    // B3：启动时是否恢复上次退出时保留的标签会话（[session] restore_last_tabs）。
    // 退出时 [tabs] 快照照常写入；仅当此开关为 true，启动才恢复上次标签。默认 false。
    bool restore_last_tabs = false;

    // 启动自动续读总开关（[general] remember_last_file）：关闭时启动不再按
    // stats lastOpenUs 自动续读最近一本（MRU 菜单与"继续阅读"不受影响）。默认 true。
    bool remember_last_file = true;

    // P1：默认阅读模式（[general] default_layout_mode / default_continuous）。
    // 仅作初始值来源：新装用户或 [reading_view] 缺相应键时用于初始化；
    // 已有显式 [reading_view] 值不覆盖。default_layout_mode 0..3。
    int default_layout_mode = 0;
    bool default_continuous = false;

    // E1 阅读视图三模式（[reading_view] 段）：双页 / 竖排 / FXL 双页联动。
    // 持久态原落在独立 reading_view.ini，已并入 settings.toml（Render 层
    // ReadingViewPrefs 读写同一节；此处持有同值，保证 save_global 不丢节）。
    bool reading_two_page = false;   // F6 双页模式总开关
    bool reading_vertical = false;   // F18 竖排排版
    bool reading_fxl_dual = true;    // F5 FXL 是否联动双页
    int  reading_layout_mode = 0;    // A1 四模式镜像（0..3，同 ReadingViewPrefs.layout_mode）；
                                     // 读写镜像齐全后 save_global 重建节不再把 Facing 漂移为其他模式
    bool reading_continuous = false; // 分页设计 B：连续/分页正交轴镜像（同 ReadingViewPrefs.continuous）；
                                     // 缺镜像会让 save_global 重建 [reading_view] 时丢掉 continuous 键

    // P5：自定义数据保存位置（[storage] data_dir，UTF-8 绝对路径，空=默认）。
    // 生效对象：Books.db / Time.db 等记录库与统计读取目录；
    // settings.toml 本身仍落在 plat::config_dir()（覆盖值需随 toml 持久化，
    // 不能自举到自定义目录）。无效/不可写时宿主回退默认目录并状态栏提示。
    std::string data_dir;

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

    // v1 Settings.db → TOML 一次性合并：九开关仅在 settings.toml 未显式记录
    // （缺省/缺失键）时写入；TOML 已有值一律保留不覆盖。合并后随 save_global 落盘。
    void mergeLegacySettings(const LegacySettingsV1& legacy);

};

// P5.2：统一数据根解析单点（自由函数，带设置实例便于测试工程独立链接）。
// 优先级：
//   1) SR_SETTINGS_DIR 环境变量（无头验证/便携部署沙盒，语义不变）；
//   2) [storage] data_dir 自定义目录（create_directories + 写探测；失败置
//      *fellBack=true 并回退默认）；
//   3) 默认 = plat::config_dir()（Windows %APPDATA%\SimpleReader）——与
//      settings.toml 同目录，配置与数据统一存放。
// 返回 UTF-8 路径，含尾分隔符。消费方：记录库（Books.db/Time.db）、章节统计、
// 字体缓存、logs/crashes、无头验证钩子等一切数据落盘；settings.toml 本身仍固定
// 在 plat::config_dir()（data_dir 设置需要它承载，不能自举到自定义目录）。
std::string effective_data_dir(const AppSettings& s, bool* fellBack = nullptr);

