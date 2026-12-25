#pragma once

#include <string>
#include <cstring>
#include <map>
#include <vector>
#include <cstdint>
#include <functional>

// E5 可移植颜色：Color4F / ColorRGBA8 已抽到 Core/ColorTypes.height（Core 与 App 共用，
// 消除 Theme.height → AppSettings.height 的头文件层依赖）；此处 include 保持既有消费方零改动。
#include "../Core/ColorTypes.h"
// 阅读状态根：排版相关项的单一枚举 + 指纹（纯标准库，无 App 依赖）。
#include "../Render/ReadingState.h"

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
// 并入 setting.toml（仅补缺省键，已显式存在的值不动）；旧库改名 .bak 留档。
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
    // S2：本次加载发现配置损坏（解析失败）时，原文件已复制留档，这里记下留档名。
    // 只在内存里，不写回 TOML。
    bool        settingsRecovered = false;
    std::string settingsArchiveName;
    // S2：类型不匹配（如 font_size 写成字符串）的键路径，已按默认值回落并留痕。
    std::vector<std::string> settingsTypeMismatches;
    bool enableCSS = true;   // 默认启用 css
    // 公式渲染固定走原生 el_math（可选中/随字号与主题）；旧 math_render 键仅
    // 兼容读取后忽略，setting.toml 保存时不再写回。
    bool enableEPUBFonts = true;
    bool enableGlobalCSS = true;
    // B 平滑滚动：默认开启（设置 → 交互卡片可关；关闭即恢复滚轮即时步进）。
    bool enableScrollAnimation = true;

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

    int font_size = 16;
    // 行距倍数：渲染前一律取整到设备像素（16 × 1.7 → 27 px），见
    // reading::build_typography_css。1.7 ≈ 27/16，落在 CJK 正文 1.65–1.85 带内。
    float line_height = 1.7f; //倍数
    // 流式正文档心边距（CSS px）。页族书（分页/FXL）恒贴边，不使用此值。
    // 默认 16 = 旧硬编码值，老用户升级后版式逐像素不变。
    int   body_margin_px = 16;
    int document_width = 600;
    // 界面缩放（DPI 倍率）：0 = 跟随系统，其余为 100/125/150/175/200。
    // 只决定「1 CSS px 折多少设备像素」，不参与字号/版心计算（不重排）。
    int ui_scale = 0;
    // SIMP-123 界面（UI）字体族（[display] ui_font_family）：除正文外的全部界面文字
    // （菜单栏/目录栏/状态栏/弹出菜单/设置页…）的字体。空串 = 自动：Windows 用
    // "Microsoft YaHei UI"（微软雅黑 UI），其它平台沿用系统默认。不碰正文字体。
    std::string ui_font_family;
    // 夜间图片亮度（[display] image_dim）：0 原样 / 1 调暗（0.85）/ 2 更暗（0.75）。
    // 跟随主题：亮色主题下任何档位都不压暗；默认「调暗」。
    int image_dim = 1;
    // 版心宽度模式：0=跟随窗口（layout_w=可用宽，随 resize 重排）；
    // 1=固定宽度（layout_w=document_width，窗口内水平居中）。
    int width_mode = 1;

    // P1 分页模式：0=连续滚动，1=分页（A4 等页型，整页适配窗口）
    int page_mode = 0;
    int ui_lang = 0;            // 界面语言：0=跟随系统, 1=简体中文, 2=English
    // 注：page_preset / page_w_mm / page_h_mm / page_margin_mm 与 page_margin()/
    // page_content_w/h()/page_phys_w/h() 已删除——全仓零消费方（「分页模式」当前只是
    // 视口分页，A4 版式未实现）。旧 setting.toml 里残留的这几个键会被 load 忽略。

    int default_font_size = 16;
    float default_line_height = 1.7f;
    int default_document_width = 600;   // 与 document_width 初始值一致，否则"重置宽度"会跳到 800
    std::string font_name = "Georgia";
    // 中文字面与西文字面分开：CJK 区段用这一族，拉丁仍用 font_name。
    // 空串 = 完全交给 font_name 的族与通用族（旧行为）。默认雅黑：宋体在 16px/1.25
    // 下笔画只有 1px 宽，墨覆盖率仅 ~8.3%，比雅黑 ~14.9% 少四成，正文会显灰发虚。
    std::string cjk_font_name = "Microsoft YaHei";

    // P2-e（审阅第 2 轮）：重置默认值必须与 font_name 初始值同源（Georgia），
    // 否则「恢复默认」会把正文字体跳到雅黑——同文件 default_document_width 的
    // 注释（:101）已明确要求这一条。字体对话框的中文回退候选走 cjk_font_name，
    // 两者职责已分开。
    std::string default_font_name = "Georgia";

    // 字体查找目录（setting.toml [fonts]）：默认系统字体目录。取值为 fontconfig
    // 认识的字面路径或占位符（WINDOWSFONTDIR / LOCAL_APPDATA_FONTCONFIG_CACHE）。
    // 空数组 = 只用 fontconfig 内置默认；cache_dir 为空 = 不写缓存目录。
    std::vector<std::string> font_dirs{ "WINDOWSFONTDIR" };
    std::string font_cache_dir = "LOCAL_APPDATA_FONTCONFIG_CACHE";

    // E4：快捷键自定义（setting.toml [keys]：动作名 → 手势串，如 "Ctrl+Shift+T"；
    // 多手势 ';' 分隔；空串=禁用该项。动作名清单见 wx_shell kAccelDefs）
    std::map<std::string, std::string> keys;

    int tooltip_width = 500;
    std::string appName = "Simple Reader";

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

    // 显示主题：0 白天 / 1 夜间。阶段 E：不再持久化，运行期真源为 theme::is_dark()；
    // 仅在 load 旧配置时读取，用于 theme_id 一次性迁移，故保留该字段。
    int night_mode = 0;

    // D7 排版参数（经全局 CSS 注入；0=关闭）
    int paragraph_spacing_px = 0;    // 段间距
    // 首行缩进默认 2em：中文排版的默认预期就是两字缩进，顶格显得塌。
    // 注入的是零优先级选择器（:where(p)），作者 CSS 声明了 text-indent 就以作者为准。
    float first_line_indent_em = 2.0f;  // 首行缩进（em）
    // 两端对齐默认开：中文正文的常规排法（实测行内每字 0.24px、拉丁词间 0.63~2.76px，
    // 无大空隙），作者 CSS 的 text-align 仍然优先。
    bool text_align_justify = true; // 两端对齐
    // 中西文（汉字 ↔ 拉丁字母/数字）之间的额外间隙（em）。0 = 关（默认）。
    // 只作用于绘制笔位，不参与版式测量 —— 开启后换行结果与关闭时一致。
    float cjk_latin_spacing_em = 0.0f;
    // 相邻全角标点挤压：连续出现的第二个及以后的全角标点压到 0.5em（默认开）。
    // 单一真源。度量与绘制都必须走 reading::punct_step_em()；开关变化必须让
    // layout_key 变化（度量缓存/章高表随之失效），否则「拨了开关行宽不变」。
    bool punct_compress = true;

    // M4 正文覆盖：书内 CSS 的 pt 字号 / !important 字体不得改写用户设置
    bool body_font_override = false;         // 字号覆盖（[typography] body_font_override）
    bool body_font_family_override = false;  // 字体覆盖（[typography] body_font_family_override）

    // D6 自动滚屏：0=关，>0 = 恒速（像素/秒）
    int autoscroll_px = 0;

    // F2.4 状态栏信息位逐项显隐：INI [statusbar] 段（键=项名，见 Constants.height
    // kStatusItems 的 ini_key；值 0/1）。无记录的键 = 显示（默认全 1 = 现集合）。
    std::map<std::string, int> statusbar_items;
    // [statusbar] 段版本。2 = C17（字段默认全开）之后的语义；缺键 = 2026-12-22 那版
    // （六个字段被 save_doc 全量写成显式 0，那不是用户点的）。读到缺 schema 的旧文件时
    // apply_doc 把这几项的显式 0 翻成 1 并落 schema=2；有 schema 的文件一律不动。
    int statusbar_schema = 2;
    // 字段默认显隐的唯一出口：三处调用（status_item_visible / save_doc / apply_doc）都
    // 走这里，改默认只改这一处，三侧口径不可能分叉。
    // C17（2026-12-23 用户裁定）：「不要把我状态栏的条目帧率那些字段给隐藏了，我要看，
    // 不要设置成调试模式才有，靠字段选择」+「用户自己定」⇒ **默认全部可见**，显隐只由
    // 状态栏右键「字段」勾选决定。2026-12-22 曾把帧率/渲染当「诊断项」默认关，那等于
    // 用隐藏字段当调试开关（用户报的就是这一条）。宽度不够时由 StatusBarView 按
    // drop_order 收缩，不改默认显隐。
    // 默认不勾的字段（未写进 [statusbar] 时生效）：
    //   progress —— 与 page 同义（SIMP-74：1280 下「节/页/进度」三处位置读数并存），
    //               腾出的宽度给告警槽；仍可在右键「字段」里勾回来。
    //   frame_rate / render_speed —— 诊断类数据，勾选才占宽（C17 仍满足：显隐只看勾选，
    //               不再挂 SR_DEBUG）。勾上后进了预算也只降级、不消失。
    static bool status_item_default_off(const char* key)
    {
        if (!key) return false;
        return std::strcmp(key, "progress") == 0 ||
               std::strcmp(key, "frame_rate") == 0 ||
               std::strcmp(key, "render_speed") == 0;
    }
    bool status_item_visible(const char* key) const
    {
        if (!key) return true;                    // 清单外窗格（如历史遗留 HOVER_FONT）恒显示
        const auto it = statusbar_items.find(key);
        if (it == statusbar_items.end()) return !status_item_default_off(key);
        return it->second != 0;
    }

    // C2：主题（0=light/1=sepia/2=dark/3=green/4=contrast；night_mode 为 dark 旧别名）
    int theme_id = 0;

    // F7：主题模式（[theme] mode）：0=手动预设（theme_id）；1=跟随 Windows 深浅色；
    // 2=自定义三色（custom_bg/fg/accent，hex）。auto 模式轮询系统外观并切换预设。
    int theme_mode = 1;   // 0 手动 / 1 跟随系统 / 2 自定义（默认跟随系统，见 [theme] mode）
    std::string custom_bg;      // 自定义背景色 #rrggbb（空=未设置）
    std::string custom_fg;      // 自定义前景（正文/主文字）色
    std::string custom_accent;  // 自定义强调色

    // F12：最近打开 MRU（[mru] 段，按最近在前；容量 mru_max 条）。
    std::vector<std::string> mru;
    int mru_max = 10;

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

    // S-2：多标签页总开关（[session] enable_tabs）。默认关闭：关闭时全局只保留
    // 一个阅读视图——开新书替换当前书、标签栏隐藏、启动不恢复上次标签；
    // 开启后每本书各占一个标签（标签栏在 ≥2 个标签时显示）。
    bool enable_tabs = false;

    // 启动自动续读总开关（[general] remember_last_file）：关闭时启动不再按
    // stats lastOpenUs 自动续读最近一本（MRU 菜单与"继续阅读"不受影响）。默认 true。
    bool remember_last_file = true;

    // P1：默认阅读模式（[general] default_layout_mode / default_continuous）。
    // 仅作初始值来源：新装用户或 [reading_view] 缺相应键时用于初始化；
    // 已有显式 [reading_view] 值不覆盖。default_layout_mode 0..3。
    int default_layout_mode = 0;
    bool default_continuous = false;

    // E1 阅读视图三模式（[reading_view] 段）：双页 / 竖排 / FXL 双页联动。
    // 持久态原落在独立 reading_view.ini，已并入 setting.toml（Render 层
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
    // setting.toml 本身仍落在 plat::config_dir()（覆盖值需随 toml 持久化，
    // 不能自举到自定义目录）。无效/不可写时宿主回退默认目录并状态栏提示。
    std::string data_dir;

    // C1：窗口位置记忆（-1 = 未记录；壳层退出前经 save_window_rect 写入）
    int win_x = -1;
    int win_y = -1;
    int win_w = -1;
    int win_h = -1;
    bool win_maximized = false;
    // 全屏记忆。当前 SDL 兼容层的 ShowFullScreen 是空桩（恒返回 false），
    // 记录它 + 尝试应用是为了将来后端实现后立即生效；被拒时留痕不静默。
    bool win_fullscreen = false;
    void save_window_rect(int x, int y, int w, int h, bool maximized) {
        win_x = x; win_y = y; win_w = w; win_h = h; win_maximized = maximized;
    }

    // 漫画阅读（页面族：DjVu/CBZ）
    bool comic_rtl = false;        // 右开（日漫方向）：翻页顺序反转
    bool comic_fit_width = true;   // 适宽（页面显示用）

    // ---- 书内覆盖层（SIMP-29）----
    // [books.<书hash>] 节：一本书的「自定义设置」。键 = reading::book_key(pct,size,mtime)
    // 的十六进制串。use_custom=false 时值一律不读（等价于跟随全局）。
    // 节里同时记 path，供「书被删掉」时清理残留覆盖项（prune_book_overrides）。
    std::map<std::string, reading::BookOverride> book_overrides;

    // 本书是否使用自定义设置（无记录 = false）。
    bool book_custom(const std::string& hash) const {
        const auto it = book_overrides.find(hash);
        return it != book_overrides.end() && it->second.use_custom;
    }
    const reading::BookOverride* book_override(const std::string& hash) const {
        const auto it = book_overrides.find(hash);
        return it == book_overrides.end() ? nullptr : &it->second;
    }
    void set_book_override(const std::string& hash, reading::BookOverride ov) {
        book_overrides[hash] = std::move(ov);
    }
    void clear_book_override(const std::string& hash) { book_overrides.erase(hash); }
    // 删掉「书已不存在」的覆盖项；返回清理条数。exists 为空时用 std::filesystem::exists。
    std::size_t prune_book_overrides(const std::function<bool(const std::string&)>& exists = {});

    // 把当前字段映射成阅读状态值（唯一映射点；排版/缓存指纹都从这里出）。
    // 注意：书内覆盖生效期间，这些字段是「生效值镜像」，权威全局默认在 global_values。
    reading::ReadingValues reading_values() const;
    // 反向映射：values → 排版字段（负值/越界一律钳制）。
    void write_values(const reading::ReadingValues& v);

    // 全局默认的权威副本。书内覆盖开启时字段镜像 = 覆盖值，磁盘永远写这一份，
    // 因此「书内覆盖不会污染全局默认」由存储层结构保证，不靠调用方自觉。
    reading::ReadingValues global_values;
    // 当前是否正在用某本书的覆盖值（save_global 据此临时换回全局再落盘）。
    bool book_layer_active = false;

    // 全局设置持久化：setting.toml（toml++；旧 settings.ini 迁移后改名 settings.ini.bak）
    // 路径：Windows %APPDATA%\SimpleReader，Linux $XDG_CONFIG_HOME|~/.config/SimpleReader；
    //       SR_SETTINGS_DIR 环境变量可覆盖（测试/便携部署用）。
    void load_global();
    // includeState=false：只写 TOML（设置页按批落盘用），跳过 State.db 的
    // tabs/toc 重建——这两项由标签/目录操作各自保存，无需每次勾选都重写。
    void save_global(bool includeState = true);

    // v1 Settings.db → TOML 一次性合并：九开关仅在 setting.toml 未显式记录
    // （缺省/缺失键）时写入；TOML 已有值一律保留不覆盖。合并后随 save_global 落盘。
    void mergeLegacySettings(const LegacySettingsV1& legacy);

};

// P5.2：统一数据根解析单点（自由函数，带设置实例便于测试工程独立链接）。
// 优先级：
//   1) SR_SETTINGS_DIR 环境变量（无头验证/便携部署沙盒，语义不变）；
//   2) [storage] data_dir 自定义目录（create_directories + 写探测；失败置
//      *fellBack=true 并回退默认）；
//   3) 默认 = plat::config_dir()（Windows %APPDATA%\SimpleReader）——与
//      setting.toml 同目录，配置与数据统一存放。
// 返回 UTF-8 路径，含尾分隔符。消费方：记录库（Books.db/Time.db）、章节统计、
// 字体缓存、logs/crashes、无头验证钩子等一切数据落盘；setting.toml 本身仍固定
// 在 plat::config_dir()（data_dir 设置需要它承载，不能自举到自定义目录）。
std::string effective_data_dir(const AppSettings& s, bool* fellBack = nullptr);

// setting.toml 的绝对 UTF-8 路径（固定落在 plat::config_dir()，与 SR_SETTINGS_DIR
// 沙盒一致）。供「高级设置」菜单用系统默认编辑器直接打开。
std::string settings_file_path();

