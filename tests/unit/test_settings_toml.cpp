// batch23：设置持久化 TOML 引擎回归
//   1) roundtrip：全 section 写→读→值相等（含 UTF-8 字体名 / [statusbar]）
//   2) defaults：无配置文件时套全默认值
// 测试目录经 SR_SETTINGS_DIR 隔离；旧 INI 迁移链路已退役，TOML 为唯一配置源。

#include "../App/AppSettings.h"
#include "../Book/StatsCsv.h"
#include "../Platform/Platform.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#if defined(_WIN32)
#include <windows.h>
#endif
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include "TempDir.h"

namespace fs = std::filesystem;

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

static void set_settings_dir(const fs::path& dir)
{
    const std::string p = dir.lexically_normal().generic_string();
    plat::set_env("SR_SETTINGS_DIR", p.c_str());
}

static fs::path test_dir(const char* name)
{
    fs::path dir = sr_test::temp_root("settings_toml") / name;
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    return dir;
}

static void fill_all(AppSettings& s)
{
    // [view]
    s.night_mode = 0;   // 0 才能验证 background 自定义值
    s.page_mode = 1;
    s.ui_lang = 2;
    s.enableCSS = false;
    s.enableEPUBFonts = false;
    s.enableGlobalCSS = false;
    s.enableScrollAnimation = true;
    s.enableHoverPreview = false;
    s.enableClickPreview = false;
    s.enableCustomFont = true;
    s.enableFontRealtimePreview = false;
    s.displayTOC = false;
    s.displayStatusBar = false;
    s.displayMenuBar = false;
    s.displayScrollBar = false;
    s.displayFrameRate = false;
    s.autoscroll_px = 55;
    // [comic]
    s.comic_rtl = true;
    s.comic_fit_width = false;
    // [typography]
    s.font_size = 22;
    s.line_height = 1.75f;
    s.document_width = 720;
    s.tooltip_width = 640;
    s.font_name = "微软雅黑";   // UTF-8 中文
    s.background_color = Color4F{ 10.0f / 255.0f, 20.0f / 255.0f, 30.0f / 255.0f, 1.0f };
    s.paragraph_spacing_px = 7;
    s.first_line_indent_em = 2.25f;
    s.text_align_justify = true;
    s.body_font_override = true;
    s.body_font_family_override = true;
    // [window]
    s.win_x = 11; s.win_y = 22; s.win_w = 800; s.win_h = 600; s.win_maximized = true;
    // [theme]
    s.theme_id = 3;
    // [statusbar]
    s.statusbar_items.clear();
    s.statusbar_items["info"] = 0;
    s.statusbar_items["progress"] = 0;
    s.statusbar_items["current"] = 1;
    s.statusbar_items["format"] = 0;
    s.statusbar_items["hover_text"] = 0;
    // E4 [keys]：快捷键自定义（覆盖 + 禁用两种形态）；A4-9 表内动作名一并回环。
    s.keys["font_bigger"] = "Ctrl+Q";
    s.keys["tab_close"] = "";        // 空串 = 禁用
    s.keys["open"] = "Ctrl+P";
    s.keys["nav_back"] = "Alt+Left;Ctrl+[";   // 多手势
    // A2 [toc_state]：按书目录展开节点（哈希键 + UTF-8 id 数组回环）
    s.toc_state["1a2b3c4d5e6f7890"] = { "OEBPS/chapter1.xhtml", "OEBPS/chapter2.xhtml#s1" };
    s.toc_state["0f0f0f0f0f0f0f0f"] = { "第一章" };
    // B3 [session]：标签会话恢复开关（与 [keys] 等段共存回环）
    s.restore_last_tabs = true;
    // S-2 [session]：多标签页总开关（默认关，此处置开验证回环）
    s.enable_tabs = true;
    // [general] remember_last_file（启动自动续读总开关）与 [reading_view] 三模式
    s.remember_last_file = false;
    // P1 [general]：默认阅读模式初始值来源
    s.default_layout_mode = 2;
    s.default_continuous = true;
    s.reading_two_page = true;
    s.reading_vertical = true;
    s.reading_fxl_dual = false;
    // P5 [storage]：自定义数据保存位置（含中文/空格路径回环）
    s.data_dir = "D:/Books/SimpleReader 数据";
    // N3 [background]：自定义背景图（含中文路径回环；居中模式；压暗 0.75）
    s.bg_image_path = "D:/Books/背景图.png";
    s.bg_image_mode = 2;
    s.bg_image_dim = 0.75f;
    // SIMP-123 [display] ui_font_family：界面（UI）字体族回环
    s.ui_font_family = "Microsoft YaHei UI";
}

static void verify_all(const AppSettings& a, const AppSettings& b)
{
    CHECK(a.night_mode == b.night_mode);
    CHECK(a.page_mode == b.page_mode);
    CHECK(a.ui_lang == b.ui_lang);
    CHECK(a.enableCSS == b.enableCSS);
    CHECK(a.enableEPUBFonts == b.enableEPUBFonts);
    CHECK(a.enableGlobalCSS == b.enableGlobalCSS);
    CHECK(a.enableScrollAnimation == b.enableScrollAnimation);
    CHECK(a.enableHoverPreview == b.enableHoverPreview);
    CHECK(a.enableClickPreview == b.enableClickPreview);
    CHECK(a.enableCustomFont == b.enableCustomFont);
    CHECK(a.enableFontRealtimePreview == b.enableFontRealtimePreview);
    CHECK(a.displayTOC == b.displayTOC);
    CHECK(a.displayStatusBar == b.displayStatusBar);
    CHECK(a.displayMenuBar == b.displayMenuBar);
    CHECK(a.displayScrollBar == b.displayScrollBar);
    CHECK(a.displayFrameRate == b.displayFrameRate);
    CHECK(a.autoscroll_px == b.autoscroll_px);
    CHECK(a.comic_rtl == b.comic_rtl);
    CHECK(a.comic_fit_width == b.comic_fit_width);
    CHECK(a.font_size == b.font_size);
    CHECK(a.line_height == b.line_height);
    CHECK(a.document_width == b.document_width);
    CHECK(a.tooltip_width == b.tooltip_width);
    CHECK(a.font_name == b.font_name);
    CHECK(static_cast<int>(a.background_color.r * 255.0f + 0.5f) ==
          static_cast<int>(b.background_color.r * 255.0f + 0.5f));
    CHECK(static_cast<int>(a.background_color.g * 255.0f + 0.5f) ==
          static_cast<int>(b.background_color.g * 255.0f + 0.5f));
    CHECK(static_cast<int>(a.background_color.b * 255.0f + 0.5f) ==
          static_cast<int>(b.background_color.b * 255.0f + 0.5f));
    CHECK(a.paragraph_spacing_px == b.paragraph_spacing_px);
    CHECK(a.first_line_indent_em == b.first_line_indent_em);
    CHECK(a.text_align_justify == b.text_align_justify);
    CHECK(a.body_font_override == b.body_font_override);
    CHECK(a.body_font_family_override == b.body_font_family_override);
    CHECK(a.win_x == b.win_x);
    CHECK(a.win_y == b.win_y);
    CHECK(a.win_w == b.win_w);
    CHECK(a.win_h == b.win_h);
    CHECK(a.win_maximized == b.win_maximized);
    CHECK(a.theme_id == b.theme_id);
    static const char* const keys[] = {
        "info", "progress", "current", "time", "font_name", "font_size",
        "line_height", "doc_width", "zoom", "format", "frame_rate", "hover_text" };
    for (const char* k : keys) {
        if (a.status_item_visible(k) != b.status_item_visible(k)) {
            const int ai = a.statusbar_items.count(k) ? a.statusbar_items.at(k) : -1;
            const int bi = b.statusbar_items.count(k) ? b.statusbar_items.at(k) : -1;
            std::printf("[ROUNDTRIP] key=%s a=%d b=%d aItems=%d bItems=%d | ", k,
                        a.status_item_visible(k) ? 1 : 0, b.status_item_visible(k) ? 1 : 0, ai, bi);
        }
        CHECK(a.status_item_visible(k) == b.status_item_visible(k));
    }
    // E4 [keys]：覆盖值/禁用语义/多手势原样回环（按 a 侧集合对比，迁移用例可为空）
    CHECK(a.keys.size() == b.keys.size());
    for (const auto& [k, v] : a.keys)
    {
        const auto it = b.keys.find(k);
        CHECK(it != b.keys.end() && it->second == v);
    }
    // A2 [toc_state]：按书展开节点集合原样回环
    CHECK(a.toc_state == b.toc_state);
    // B3 [session]：标签会话恢复开关原样回环
    CHECK(a.restore_last_tabs == b.restore_last_tabs);
    // S-2 [session]：多标签页总开关原样回环
    CHECK(a.enable_tabs == b.enable_tabs);
    // [general] / [reading_view]：启动续读总开关与阅读视图三模式原样回环
    CHECK(a.remember_last_file == b.remember_last_file);
    // P1 [general]：默认阅读模式初始值原样回环
    CHECK(a.default_layout_mode == b.default_layout_mode);
    CHECK(a.default_continuous == b.default_continuous);
    CHECK(a.reading_two_page == b.reading_two_page);
    CHECK(a.reading_vertical == b.reading_vertical);
    CHECK(a.reading_fxl_dual == b.reading_fxl_dual);
    // P5 [storage]：自定义数据目录原样回环
    CHECK(a.data_dir == b.data_dir);
    // N3 [background]：背景图路径 / 模式 / 压暗系数原样回环（系数按百分位取整比对）
    CHECK(a.bg_image_path == b.bg_image_path);
    CHECK(a.bg_image_mode == b.bg_image_mode);
    CHECK(static_cast<int>(a.bg_image_dim * 100.0f + 0.5f) ==
          static_cast<int>(b.bg_image_dim * 100.0f + 0.5f));
    // SIMP-123 [display]：界面（UI）字体族原样回环
    CHECK(a.ui_font_family == b.ui_font_family);
}

static void test_roundtrip()
{
    const fs::path dir = test_dir("sr_settings_toml_roundtrip");
    set_settings_dir(dir);

    AppSettings a;
    fill_all(a);
    a.save_global();
    CHECK(fs::exists(dir / "setting.toml"));

    AppSettings b;
    b.load_global();
    verify_all(a, b);
    std::printf("[ROUNDTRIP] %s\n", g_fail == 0 ? "OK" : "FAIL");
}

static void test_defaults()
{
    const fs::path dir = test_dir("sr_settings_toml_defaults");
    set_settings_dir(dir);

    AppSettings a;
    a.load_global();   // 无 toml/ini：全默认值
    CHECK(a.font_size == 16);
    CHECK(a.line_height == 1.7f);
    CHECK(a.document_width == 600);
    CHECK(a.font_name == "Georgia");   // B8：默认正文字体族（空配置回退值）
    CHECK(a.theme_id == 0);
    // 状态栏逐项显隐：[statusbar] 段覆盖全部持久化键（page/…/hover_text/open_time 共 18 项，
    // C17 起含 perf_detail），
    // 无配置时全部为显示（1）；键集以 AppSettings.cpp 的 kStatusKeys 为准。
    // open_time 只在 SR_TRACE=open 诊断下有内容（无数据时该段不渲染），键本身照常持久化。
    const char* const kStatusKeys[] = {"page", "info", "progress", "current", "time",
                                       "font_name", "font_size", "line_height", "doc_width",
                                       "zoom", "format", "encoding", "frame_rate",
                                       "render_speed", "perf_detail", "hover_text",
                                       "open_time", "section"};
    CHECK(a.statusbar_items.size() == sizeof(kStatusKeys) / sizeof(kStatusKeys[0]));
    for (const char* k : kStatusKeys) {
        // 默认可见性以 AppSettings::status_item_default_off 为准：C17 起全部默认开。
        // **不要在这里写死「恒为 1」**——字段默认值改了会让整节假红
        // （2026-12-23 就是「section 字段没登记进本清单」把这一节拖红的）。
        const int want = AppSettings::status_item_default_off(k) ? 0 : 1;
        CHECK(a.statusbar_items.at(k) == want);
        CHECK(a.status_item_visible(k) == (want != 0));
    }
    // C17（2026-12-23）：这六个字段曾按「诊断项/有无即时反馈」默认关；默认值一旦回到
    // 默认关，状态栏就又把用户要看的帧率/渲染藏起来了。按字面钉死要求，不跟着实现漂移。
    for (const char* k : {"frame_rate", "render_speed", "zoom", "doc_width", "encoding", "time"})
        CHECK(!AppSettings::status_item_default_off(k));
    CHECK(!a.restore_last_tabs);   // B3：默认不恢复上次标签
    CHECK(!a.enable_tabs);         // S-2：默认关闭多标签页（单阅读视图）
    CHECK(a.toc_state.empty());    // A2：默认无目录展开记录（首次开书全展开）
    CHECK(a.remember_last_file);            // [general]：默认记住上次打开的文件
    CHECK(a.default_layout_mode == 0);      // P1：默认布局单页
    CHECK(!a.default_continuous);           // P1：默认分页（非连续）
    CHECK(!a.reading_two_page);             // [reading_view]：默认单页
    CHECK(!a.reading_vertical);
    CHECK(a.reading_fxl_dual);
    CHECK(a.data_dir.empty());      // P5：默认空串 = 默认数据目录
    CHECK(a.bg_image_path.empty()); // N3：默认无背景图
    CHECK(a.bg_image_mode == 0);    // N3：默认平铺
    CHECK(static_cast<int>(a.bg_image_dim * 100.0f + 0.5f) == 60); // N3：默认压暗 0.6
    std::printf("[DEFAULTS] %s\n", g_fail == 0 ? "OK" : "FAIL");
}

// P5：CSV 拼装回归——BOM / CRLF / RFC4180 转义 / 空数据表头 / 中文不丢字。
static void test_csv()
{
    using namespace stats_csv;

    // 1) 空报表：仍输出 BOM + 各段表头，不崩。
    const std::string empty = build_report(Report{});
    CHECK(empty.size() >= 3);
    CHECK(empty.compare(0, 3, "\xEF\xBB\xBF") == 0);
    CHECK(empty.find("section,overview") != std::string::npos);
    CHECK(empty.find("section,books") != std::string::npos);
    CHECK(empty.find("section,days") != std::string::npos);
    CHECK(empty.find("\r\n") != std::string::npos);
    CHECK(empty.find('\n') != std::string::npos);
    // 空报表不得出现裸 LF（必须全部 CRLF）。
    for (size_t i = 0; i + 1 < empty.size(); ++i)
        if (empty[i] == '\n') CHECK(empty[i - 1] == '\r');

    // 2) 转义：逗号 / 双引号 / 换行 / 中文。
    Report r;
    r.generatedAt = "2026-11-25 12:00:00";
    r.totalSec = 3600;
    BookRow b;
    b.title = "三体, 全集 \"典藏\" 版";
    b.author = "刘慈慈\n";
    b.path = "D:/Books/a,b.epub";
    b.totalSec = 1800;
    b.openCount = 3;
    b.totalWords = 120000;
    b.lastRead = "2026-11-25";
    r.books.push_back(b);
    DayRow d; d.date = "2026-11-25"; d.sec = 600;
    r.days.push_back(d);

    const std::string csv = build_report(r);
    CHECK(csv.compare(0, 3, "\xEF\xBB\xBF") == 0);
    // 含逗号/引号/换行的字段必须被双引号包裹，内部引号翻倍。
    CHECK(csv.find("\"三体, 全集 \"\"典藏\"\" 版\"") != std::string::npos);
    CHECK(csv.find("\"刘慈慈\n\"") != std::string::npos);
    CHECK(csv.find("\"D:/Books/a,b.epub\"") != std::string::npos);
    // 中文 UTF-8 原样保留。
    CHECK(csv.find("刘慈慈") != std::string::npos);
    // 数值列落表。
    CHECK(csv.find("3600") != std::string::npos);
    CHECK(csv.find("120000") != std::string::npos);
    CHECK(csv.find("2026-11-25") != std::string::npos);
    std::printf("[CSV] %s\n", g_fail == 0 ? "OK" : "FAIL");
}

// 旧 Settings.db（v1）九开关 → g_cfg 字段往返：写→落盘→重载逐键相等。
static void test_legacy_switches_roundtrip()
{
    const fs::path dir = test_dir("sr_settings_toml_legacy_sw");
    set_settings_dir(dir);

    AppSettings a;
    a.load_global();
    a.enableEPUBFonts = false;
    a.enableScrollAnimation = true;
    a.enableHoverPreview = false;
    a.enableClickPreview = false;
    a.enableFontRealtimePreview = false;
    a.displayTOC = false;
    a.displayStatusBar = false;
    a.displayScrollBar = false;
    a.displayFrameRate = false;
    a.save_global();

    AppSettings b;
    b.load_global();
    CHECK(b.enableEPUBFonts == false);
    CHECK(b.enableScrollAnimation == true);
    CHECK(b.enableHoverPreview == false);
    CHECK(b.enableClickPreview == false);
    CHECK(b.enableFontRealtimePreview == false);
    CHECK(b.displayTOC == false);
    CHECK(b.displayStatusBar == false);
    CHECK(b.displayScrollBar == false);
    CHECK(b.displayFrameRate == false);
    std::printf("[LEGACY_SWITCHES_ROUNDTRIP] %s\n", g_fail == 0 ? "OK" : "FAIL");
}

// v1 Settings.db → TOML 合并：TOML 已显式存在的键不覆盖；缺失键才取旧库值。
static void test_merge_legacy_settings()
{
    const fs::path dir = test_dir("sr_settings_toml_merge");
    set_settings_dir(dir);
    {
        std::ofstream f(dir / "setting.toml", std::ios::binary);
        f << "[view]\ndisplay_frame_rate = 0\n";
    }

    AppSettings a;
    a.load_global();
    LegacySettingsV1 legacy;
    legacy.enableEPUBFonts = false;
    legacy.enableScrollAnimation = true;
    legacy.enableHoverPreview = false;
    legacy.enableClickPreview = true;
    legacy.enableFontRealtimePreview = false;
    legacy.displayTOC = false;
    legacy.displayStatusBar = true;
    legacy.displayScrollBar = false;
    legacy.displayFrameRate = true;   // TOML 显式钉为 0：不得被旧库值覆盖
    a.mergeLegacySettings(legacy);

    AppSettings b;
    b.load_global();
    CHECK(b.displayFrameRate == false);   // 显式值保留
    CHECK(b.enableEPUBFonts == false);
    CHECK(b.enableScrollAnimation == true);
    CHECK(b.enableHoverPreview == false);
    CHECK(b.enableClickPreview == true);
    CHECK(b.enableFontRealtimePreview == false);
    CHECK(b.displayTOC == false);
    CHECK(b.displayStatusBar == true);
    CHECK(b.displayScrollBar == false);
    std::printf("[MERGE_LEGACY_SETTINGS] %s\n", g_fail == 0 ? "OK" : "FAIL");
}

// C17 迁移（2026-12-23）：旧文件里六个字段的显式 0 是旧默认写下去的、不是用户的选择。
// 缺 schema 键 ⇒ 翻成 1 并落 schema=2；有 schema=2 ⇒ 用户后来的勾选一律不动（显式 0 保留）。
static void test_statusbar_schema_migration()
{
    {
        const fs::path dir = test_dir("sr_statusbar_migrate_old");
        set_settings_dir(dir);
        {
            std::ofstream f(dir / "setting.toml", std::ios::binary);
            f << R"([statusbar]
frame_rate = 0
render_speed = 0
zoom = 0
doc_width = 0
encoding = 0
time = 0
open_time = 0
page = 0
)";
        }
        AppSettings a;
        a.load_global();
        for (const char* k : { "frame_rate", "render_speed", "zoom", "doc_width", "encoding", "time",
                              "open_time" })
            CHECK(a.status_item_visible(k));      // 旧默认的 0 被翻成可见
        CHECK(!a.status_item_visible("page"));    // 不在迁移名单里的显式 0 原样保留
        CHECK(a.statusbar_schema == 2);
        a.save_global();
        {
            std::ifstream f(dir / "setting.toml", std::ios::binary);
            std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            CHECK(text.find("schema = 2") != std::string::npos);
        }
        AppSettings b;
        b.load_global();
        CHECK(b.status_item_visible("frame_rate"));   // 迁移结果本身能回环
        CHECK(!b.status_item_visible("page"));
    }
    {
        const fs::path dir = test_dir("sr_statusbar_migrate_new");
        set_settings_dir(dir);
        {
            std::ofstream f(dir / "setting.toml", std::ios::binary);
            f << R"([statusbar]
schema = 2
frame_rate = 0
open_time = 0
)";
        }
        AppSettings a;
        a.load_global();
        CHECK(!a.status_item_visible("frame_rate"));  // 新语义下的显式 0 = 用户真的关了
        CHECK(!a.status_item_visible("open_time"));
        CHECK(a.status_item_visible("render_speed"));
    }
    {
        const fs::path dir = test_dir("sr_statusbar_migrate_fresh");
        set_settings_dir(dir);
        AppSettings a;
        a.load_global();                              // 无 setting.toml：全新安装
        CHECK(a.status_item_visible("frame_rate"));
        CHECK(a.status_item_visible("render_speed"));
        CHECK(a.statusbar_schema == 2);
    }
    std::printf("[STATUSBAR_SCHEMA_MIGRATION] %s\n", g_fail == 0 ? "OK" : "FAIL");
}

// P5.2：统一数据根三态优先级——SR_SETTINGS_DIR > 自定义 data_dir（可写探测）
// > 默认 config_dir；不可写自定义目录置 fellBack 并回退。
static void test_effective_data_dir()
{
    const fs::path sandbox = test_dir("sr_eff_data_dir");         // a) 用作 SR_SETTINGS_DIR
    const fs::path custom  = test_dir("sr_eff_data_dir_custom");  // b) 用作自定义目录
    const std::string sandboxG = sandbox.lexically_normal().generic_string();

    // a) SR_SETTINGS_DIR 最高优先（即使 data_dir 已设）
    set_settings_dir(sandbox);   // 用例自身显式钉住沙盒（此前缺失：依赖前一用例遗留 env）
    AppSettings a;
    a.data_dir = custom.lexically_normal().generic_string();
    bool fb = true;
    const std::string viaEnv = effective_data_dir(a, &fb);
    CHECK(!fb);
    CHECK(viaEnv == sandboxG + "/");
    CHECK(!viaEnv.empty() && viaEnv.back() == '/');

    // b) 无 SR_SETTINGS_DIR：自定义 data_dir 生效（探测顺带建目录）
    plat::set_env("SR_SETTINGS_DIR", "");
    const std::string viaCustom = effective_data_dir(a, &fb);
    CHECK(!fb);
    CHECK(fs::exists(custom));
    CHECK(viaCustom == custom.lexically_normal().generic_string() + "/");

    // c) 自定义指向已存在文件 → 不可写，fellBack 并回退默认根
    //    （直接把该路径造成文件：先移除同名目录，ofstream 才能建出文件）
    const fs::path fileAsDir = sr_test::temp_root("settings_toml") / "sr_eff_file_as_dir";
    std::error_code ec;
    fs::remove_all(fileAsDir, ec);
    {
        std::ofstream f(fileAsDir, std::ios::binary);
        f << 'x';
    }
    a.data_dir = fileAsDir.lexically_normal().generic_string();
    const std::string viaFallback = effective_data_dir(a, &fb);
    CHECK(fb);
    CHECK(viaFallback == plat::config_dir());

    // d) data_dir 空 → 默认与 setting.toml 同目录
    a.data_dir.clear();
    CHECK(effective_data_dir(a) == plat::config_dir());

    std::printf("[EFFECTIVE_DATA_DIR] %s\n", g_fail == 0 ? "OK" : "FAIL");
}

// C3：tabs/toc_state 从 TOML 迁 State.db；TOML 旧键一次性迁移后消失；
// toc_state 超 64 本按 updated_us 截断（GC）；字段转义回环。
static void test_state_store_migration_gc()
{
    const fs::path dir = test_dir("sr_settings_toml_state_db");
    set_settings_dir(dir);
    {
        std::ofstream f(dir / "setting.toml", std::ios::binary);
        f << "[[tabs]]\n"
             "path = \"C:/Books/a\\\\tb.epub\"\n"
             "spine = 3\n"
             "offset_ratio = 0.25\n"
             "last_active_us = 42\n"
             "[toc_state]\n"
             "1a2b3c4d5e6f7890 = [\"ch1.xhtml\", \"ch2.xhtml#s1\"]\n";
    }

    AppSettings a;
    a.load_global();
    CHECK(a.tabs.size() == 1);
    CHECK(a.toc_state.size() == 1);
    a.save_global();

    std::string tomlText;
    {
        std::ifstream f(dir / "setting.toml", std::ios::binary);
        tomlText.assign(std::istreambuf_iterator<char>(f),
                        std::istreambuf_iterator<char>());
    }
    CHECK(tomlText.find("[tabs]") == std::string::npos);
    CHECK(tomlText.find("[toc_state]") == std::string::npos);
    CHECK(fs::exists(dir / "State.db"));

    AppSettings b;
    b.load_global();
    CHECK(b.tabs.size() == 1);
    CHECK(b.tabs[0].book_path == "C:/Books/a\\tb.epub");
    CHECK(b.tabs[0].spine_id == 3);
    CHECK(b.toc_state.at("1a2b3c4d5e6f7890").size() == 2);

    AppSettings c;
    c.toc_state.clear();
    for (int i = 0; i < 80; ++i)
        c.toc_state["book" + std::to_string(i)] = { "n" + std::to_string(i) };
    c.save_global();
    AppSettings d;
    d.load_global();
    CHECK(d.toc_state.size() == 64);
    CHECK(d.toc_state.count("book79") == 1);   // 最新写入的行保留
    std::printf("[STATE_STORE_MIGRATION_GC] %s\n", g_fail == 0 ? "OK" : "FAIL");
}

// 配置统一到 setting.toml：旧名 settings.toml 首次读取时改名迁移，值不丢。
static void test_legacy_file_rename()
{
    const fs::path dir = test_dir("sr_setting_toml_rename");
    set_settings_dir(dir);
    {
        std::ofstream f(dir / "settings.toml", std::ios::binary);
        f << "[view]\ndisplay_frame_rate = 0\n";
    }

    AppSettings a;
    a.load_global();
    CHECK(!a.displayFrameRate);                       // 旧文件内容被读到
    CHECK(fs::exists(dir / "setting.toml"));          // 迁移完成
    CHECK(!fs::exists(dir / "settings.toml"));        // 旧名不残留

    AppSettings b;
    b.load_global();
    CHECK(!b.displayFrameRate);                       // 再次读取仍命中新文件
    std::printf("[LEGACY_FILE_RENAME] %s\n", g_fail == 0 ? "OK" : "FAIL");
}



// 页型/页边距四个键已从 AppSettings 删除（「分页模式」当前只是视口分页，A4 版式未实现）：
// 旧 setting.toml 里残留的这四个键必须①不崩溃②被忽略③回写后消失，且不影响同段其他键。
static void test_legacy_page_keys_ignored()
{
    const fs::path dir = test_dir("sr_setting_toml_page_keys");
    set_settings_dir(dir);
    {
        std::ofstream f(dir / "setting.toml", std::ios::binary);
        f << "[view]\npage_preset = 1\nwidth_mode = 0\n"
             "[typography]\npage_w_mm = 216\npage_h_mm = 279\npage_margin_mm = 25\n"
             "font_size = 21\ndocument_width = 880\n";
    }

    AppSettings a;
    a.load_global();
    CHECK(a.font_size == 21);            // 同段其他键照常解析
    CHECK(a.document_width == 880);
    CHECK(a.width_mode == 0);

    a.save_global();
    {
        std::ifstream f(dir / "setting.toml", std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        CHECK(text.find("page_w_mm") == std::string::npos);
        CHECK(text.find("page_h_mm") == std::string::npos);
        CHECK(text.find("page_margin_mm") == std::string::npos);
        CHECK(text.find("page_preset") == std::string::npos);
        CHECK(text.find("font_size = 21") != std::string::npos);   // 其余键仍在
    }

    AppSettings b;
    b.load_global();                     // 回写后再读：值不漂
    CHECK(b.font_size == 21);
    CHECK(b.document_width == 880);
    std::printf("[LEGACY_PAGE_KEYS] %s\n", g_fail == 0 ? "OK" : "FAIL");
}

// SIMP-29 书内覆盖层 + 阅读状态值映射：
//   1) 旧 setting.toml（没有 [books] 节）加载后值不漂、覆盖集为空、挤压默认开；
//   2) 打开「本书使用自定义设置」→ 落盘 → 重读，覆盖在且**全局默认没被污染**；
//   3) 关掉自定义 → 覆盖项被删（不留半份值）；
//   4) 书文件已删 → 覆盖项在加载时清掉（残留清理），path 为空的项保留；
//   5) reading_values()/write_values() 往返一致（映射完整性）。
static void test_reading_state_persistence()
{
    const fs::path dir = test_dir("sr_reading_state_overrides");
    set_settings_dir(dir);

    // 1) 旧档兼容：只有 [typography]，没有 [books]。
    {
        std::ofstream f(dir / "setting.toml", std::ios::binary);
        f << "[typography]\nfont_size = 19\nline_height_x100 = 165\nfont_name = \"Georgia\"\n";
    }
    AppSettings a;
    a.load_global();
    CHECK(a.font_size == 19);
    CHECK(a.book_overrides.empty());     // 旧档没有覆盖层
    CHECK(a.punct_compress);             // 缺键 = 默认开（观感与挤压上线一致）
    const reading::ReadingValues gv = a.reading_values();
    CHECK(gv.font_size == 19);
    CHECK(std::abs(gv.line_height - 1.65f) < 1e-3f);

    // 5) 值 ↔ 字段往返：任何字段漏映射都会在这里红。
    {
        AppSettings b = a;
        reading::ReadingValues v = b.reading_values();
        v.font_size = 28;
        v.line_height = 1.9f;
        v.document_width = 777;
        v.width_mode = 0;
        v.font_family = "Noto Serif CJK SC";
        v.size_override = true;
        v.family_override = true;
        v.para_spacing_px = 9;
        v.first_line_indent_em = 1.25f;
        v.justify = false;
        v.cjk_latin_spacing_em = 0.12f;
        v.punct_compress = false;
        v.theme_id = 2;
        v.ui_scale = 150;
        v.css_enabled = false;
        b.write_values(v);
        const reading::ReadingValues back = b.reading_values();
        CHECK(back.font_size == 28);
        CHECK(std::abs(back.line_height - 1.9f) < 1e-3f);
        CHECK(back.document_width == 777);
        CHECK(back.width_mode == 0);
        CHECK(back.font_family == "Noto Serif CJK SC");
        CHECK(back.size_override && back.family_override);
        CHECK(back.para_spacing_px == 9);
        CHECK(std::abs(back.first_line_indent_em - 1.25f) < 1e-3f);
        CHECK(!back.justify);
        CHECK(std::abs(back.cjk_latin_spacing_em - 0.12f) < 1e-3f);
        CHECK(!back.punct_compress);
        CHECK(back.theme_id == 2);
        CHECK(back.ui_scale == 150);
        CHECK(!back.css_enabled);
        CHECK(back.diff(v) == 0);        // 往返后无差异（量化口径一致）
    }

    // 2) 覆盖落盘 + 全局默认不被污染。
    const std::string bookPath = (dir / "book.epub").generic_string();
    {
        std::ofstream bf(bookPath, std::ios::binary);
        bf << "x";
    }
    const std::string key = reading::book_key_hex(reading::book_key(bookPath, 1, 0));
    {
        AppSettings s;
        s.load_global();                  // 全局 font_size = 19
        s.global_values = s.reading_values();
        reading::BookOverride ov;
        ov.use_custom = true;
        ov.book_path = bookPath;
        ov.values = s.reading_values();
        ov.values.font_size = 34;         // 本书用 34 号
        s.set_book_override(key, ov);
        // 模拟「覆盖生效期间用户又调了字段」：字段镜像 = 覆盖值，磁盘必须写全局默认。
        s.book_layer_active = true;
        s.font_size = 34;
        s.save_global();
    }
    {
        AppSettings r;
        r.load_global();
        CHECK(r.font_size == 19);                       // 全局默认没被本书覆盖写坏
        const auto* ov = r.book_override(key);
        CHECK(ov != nullptr);
        CHECK(ov && ov->use_custom);
        CHECK(ov && ov->values.font_size == 34);        // 覆盖值原样保留
        CHECK(ov && ov->book_path == bookPath);
    }

    // 3) 关掉自定义 = 删除该项，不留残留。
    {
        AppSettings s;
        s.load_global();
        s.clear_book_override(key);
        s.save_global();
    }
    {
        AppSettings r;
        r.load_global();
        CHECK(r.book_overrides.empty());
        CHECK(!r.book_custom(key));
    }

    // 4) 残留清理：书已删的项被清，path 为空的项保留。
    {
        AppSettings s;
        s.load_global();
        reading::BookOverride dead;
        dead.use_custom = true;
        dead.book_path = (dir / "gone.epub").generic_string();   // 文件不存在
        s.set_book_override("deadbeefdeadbeef", dead);
        reading::BookOverride noPath;
        noPath.use_custom = true;
        s.set_book_override("cafebabecafebabe", noPath);
        s.save_global();
    }
    {
        AppSettings r;
        r.load_global();
        CHECK(r.book_overrides.count("deadbeefdeadbeef") == 0);   // 删书的项被清
        CHECK(r.book_overrides.count("cafebabecafebabe") == 1);    // 无路径的项保留（不误删）
    }

    std::printf("[READING_STATE_PERSISTENCE] %s\n", g_fail == 0 ? "OK" : "FAIL");
}

namespace {

// 用例本体。**注意它不自己清理目录**：清理与断言在父进程做，见 main()。
int run_suite()
{
    test_roundtrip();
    test_defaults();
    test_csv();
    test_legacy_switches_roundtrip();
    test_merge_legacy_settings();
    test_statusbar_schema_migration();
    test_state_store_migration_gc();
    test_legacy_file_rename();
    test_legacy_page_keys_ignored();
    test_reading_state_persistence();   // SIMP-29 书内覆盖层 + 状态值映射
    test_effective_data_dir();   // 置于最后：用例内清空 SR_SETTINGS_DIR（沙盒让位默认根）
    std::printf("TEST_SETTINGS_TOML: %s (failures=%d)\n", g_fail == 0 ? "ALL PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}

// 跑子进程并把它的 stdout/stderr 收进 log（父进程超时/失败时原样打印出来）。
// 为什么要管超时：卡住的子进程会让父进程永远等下去，而"永远等"在 CI 上表现成
// 一条挂死的用例——与"通过"不可区分，所以超时也是 FAIL。
int run_child(const std::string& exe, const std::string& log, bool& timed_out)
{
    namespace fs = std::filesystem;
    timed_out = false;
#if defined(_WIN32)
    const std::string cmd = "\"" + exe + "\" > \"" + log + "\" 2>&1";
    STARTUPINFOA si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    SetEnvironmentVariableA("SR_TOML_IN_CHILD", "1");
    const BOOL ok = CreateProcessA(nullptr, const_cast<char*>(cmd.c_str()), nullptr, nullptr,
                                   FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    SetEnvironmentVariableA("SR_TOML_IN_CHILD", nullptr);
    if (!ok) return -1;
    const DWORD waited = WaitForSingleObject(pi.hProcess, 60000);
    if (waited == WAIT_TIMEOUT) {
        timed_out = true;
        TerminateProcess(pi.hProcess, 99);
        WaitForSingleObject(pi.hProcess, 5000);
    }
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return static_cast<int>(code);
#else
    setenv("SR_TOML_IN_CHILD", "1", 1);
    const std::string cmd =
        "timeout 60 \"" + exe + "\" > \"" + log + "\" 2>&1";
    const int rc = std::system(cmd.c_str());
    unsetenv("SR_TOML_IN_CHILD");
    timed_out = (rc == 124);   // GNU timeout 的超时退出码
    return rc;
#endif
}

void dump_child_log(const std::string& log)
{
    std::ifstream f(log);
    if (!f) { std::printf("[child log] (no output captured at %s)\n", log.c_str()); return; }
    std::printf("[child log begin] %s\n", log.c_str());
    std::string line;
    int n = 0;
    while (std::getline(f, line) && n++ < 200) std::printf("  | %s\n", line.c_str());
    std::printf("[child log end]\n");
}

}  // namespace

// 句柄时序（不是判据放宽）：AppSettings 内部的 UI 状态库是**进程级静态单例**
// （`StateStore::get()` → State.db，WAL），其 SQLite 句柄活到进程退出。若在同一进程里
// `remove_all`，会撞 `ERROR_SHARING_VIOLATION`（ec=32）——那是"句柄还没释放"，不是
// "测试没清干净"，把它判红属假红（2026-12-21 S1 树上连跑两次稳定复现）。
// 因此：用例本体放进子进程跑，父进程等它退出（OS 回收句柄）再删目录并断言 gone=1。
// `SR_TEST_HOLD_HANDLE=1` 是这条判据的反面自证：父进程故意留一个未关句柄，
// 自清断言必须失败，用来证明它没有退化成恒真。
int main(int argc, char** argv)
{
    if (std::getenv("SR_TOML_IN_CHILD") == nullptr) {
        namespace fs = std::filesystem;
        std::error_code ec;
        const std::string exe = fs::absolute(fs::path(argc > 0 ? argv[0] : "test_settings_toml.exe"), ec).string();
        const std::string child_log =
            (sr_test::temp_root("settings_toml") / "child_stdout.txt").string();
        bool timed_out = false;
        const int rc = run_child(exe, child_log, timed_out);
        std::printf("test_settings_toml: child rc=%d timed_out=%d (用例本体在子进程跑，句柄随进程退出释放)\n",
                    rc, timed_out ? 1 : 0);
        if (timed_out) {
            dump_child_log(child_log);
            std::printf("FAIL: 子进程超时（60 s）\n");
            return 1;
        }
        if (rc != 0) {
            dump_child_log(child_log);
            std::printf("FAIL: 子进程用例失败 rc=%d\n", rc);
            return 1;
        }
        dump_child_log(child_log);
        std::FILE* held = nullptr;
        if (const char* hv = std::getenv("SR_TEST_HOLD_HANDLE"); hv && hv[0] == '1') {
            const std::string hp =
                (sr_test::temp_root("settings_toml") / "held_handle.txt").string();
            held = std::fopen(hp.c_str(), "wb");
            if (held) { std::fputs("held", held); std::fflush(held); }
            std::printf("[SELF-CHECK] holding %s open across cleanup (expect FAIL)\n", hp.c_str());
        }
        const bool clean = sr_test::cleanup_temp("settings_toml", "test_settings_toml");
        if (held) std::fclose(held);
        if (!clean) {
            std::printf("FAIL: temp artifacts not cleaned\n");
            return 1;
        }
        return 0;
    }
    return run_suite();
}
