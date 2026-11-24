// batch23：设置持久化 TOML 引擎回归
//   1) roundtrip：全 section 写→读→值相等（含 UTF-8 字体名 / [statusbar]）
//   2) 迁移：构造旧 settings.ini → load_global → settings.toml 生成 + 值一致 + ini 改名 .bak
// 测试目录经 SR_SETTINGS_DIR 隔离；迁移用例经 plat::read_legacy_ini 探测能力，
// 不具备旧 INI 引擎的平台（Linux）打印 SKIP，源码内无平台守卫桩。

#include "AppSettings.h"
#include "../platform/Platform.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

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
    fs::path dir = fs::temp_directory_path() / name;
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
    s.page_preset = 1;
    s.enableCSS = false;
    s.enableJS = true;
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
    s.displayToolbar = false;
    s.displayFrameRate = false;
    s.autoscroll_px = 55;
    // [comic]
    s.comic_rtl = true;
    s.comic_fit_width = false;
    // [typography]
    s.font_size = 22;
    s.line_height = 1.75f;
    s.document_width = 720;
    s.page_w_mm = 216;
    s.page_h_mm = 279;
    s.page_margin_mm = 12;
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
    // E4 [keys]：快捷键自定义（覆盖 + 禁用两种形态）
    s.keys["font_bigger"] = "Ctrl+Q";
    s.keys["tab_close"] = "";        // 空串 = 禁用
    s.keys["nav_back"] = "Alt+Left;Ctrl+[";   // 多手势
    // B3 [session]：标签会话恢复开关（与 [keys] 等段共存回环）
    s.restore_last_tabs = true;
}

static void verify_all(const AppSettings& a, const AppSettings& b)
{
    CHECK(a.night_mode == b.night_mode);
    CHECK(a.page_mode == b.page_mode);
    CHECK(a.ui_lang == b.ui_lang);
    CHECK(a.page_preset == b.page_preset);
    CHECK(a.enableCSS == b.enableCSS);
    CHECK(a.enableJS == b.enableJS);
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
    CHECK(a.displayToolbar == b.displayToolbar);
    CHECK(a.displayFrameRate == b.displayFrameRate);
    CHECK(a.autoscroll_px == b.autoscroll_px);
    CHECK(a.comic_rtl == b.comic_rtl);
    CHECK(a.comic_fit_width == b.comic_fit_width);
    CHECK(a.font_size == b.font_size);
    CHECK(a.line_height == b.line_height);
    CHECK(a.document_width == b.document_width);
    CHECK(a.page_w_mm == b.page_w_mm);
    CHECK(a.page_h_mm == b.page_h_mm);
    CHECK(a.page_margin_mm == b.page_margin_mm);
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
    for (const char* k : keys)
        CHECK(a.status_item_visible(k) == b.status_item_visible(k));
    // E4 [keys]：覆盖值/禁用语义/多手势原样回环（按 a 侧集合对比，迁移用例可为空）
    CHECK(a.keys.size() == b.keys.size());
    for (const auto& [k, v] : a.keys)
    {
        const auto it = b.keys.find(k);
        CHECK(it != b.keys.end() && it->second == v);
    }
    // B3 [session]：标签会话恢复开关原样回环
    CHECK(a.restore_last_tabs == b.restore_last_tabs);
}

static void test_roundtrip()
{
    const fs::path dir = test_dir("sr_settings_toml_roundtrip");
    set_settings_dir(dir);

    AppSettings a;
    fill_all(a);
    a.save_global();
    CHECK(fs::exists(dir / "settings.toml"));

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
    CHECK(a.line_height == 1.5f);
    CHECK(a.document_width == 600);
    CHECK(a.theme_id == 0);
    CHECK(a.statusbar_items.size() == 12);
    CHECK(a.status_item_visible("info"));
    CHECK(!a.restore_last_tabs);   // B3：默认不恢复上次标签
    std::printf("[DEFAULTS] %s\n", g_fail == 0 ? "OK" : "FAIL");
}

static void test_migration()
{
    const fs::path dir = test_dir("sr_settings_toml_migration");
    set_settings_dir(dir);

    const fs::path ini = dir / "settings.ini";
    const std::string ini8 = ini.lexically_normal().generic_string();
    // 构造旧 INI（ASCII 内容，值精确可控）
    const char* old_ini =
        "[view]\r\n"
        "night_mode=0\r\n"
        "page_mode=1\r\n"
        "ui_lang=2\r\n"
        "enable_css=0\r\n"
        "enable_js=1\r\n"
        "autoscroll_px=42\r\n"
        "[comic]\r\n"
        "rtl=1\r\n"
        "fit_width=0\r\n"
        "[typography]\r\n"
        "font_size=19\r\n"
        "line_height_x100=175\r\n"
        "font_name=SimSun\r\n"
        "document_width=700\r\n"
        "indent_em_x100=225\r\n"
        "justify=1\r\n"
        "body_font_override=1\r\n"
        "background=10,20,30\r\n"
        "[window]\r\n"
        "x=13\r\n"
        "y=24\r\n"
        "w=900\r\n"
        "h=640\r\n"
        "maximized=1\r\n"
        "[theme]\r\n"
        "theme_id=4\r\n"
        "[statusbar]\r\n"
        "info=0\r\n"
        "progress=0\r\n"
        "format=0\r\n";
    {
        FILE* f = plat::fopen_utf8(ini8, "wb");
        if (!f) {
            std::printf("FAIL: cannot create fixture ini\n");
            ++g_fail;
            return;
        }
        std::fwrite(old_ini, 1, std::strlen(old_ini), f);
        std::fclose(f);
    }

    // 探测平台是否具备旧 INI 引擎；不具备（Linux）→ SKIP，源码内无守卫桩
    plat::LegacyIni probe;
    if (!plat::read_legacy_ini(ini8, probe) || !probe.present) {
        std::printf("[MIGRATION] SKIP (no legacy INI engine on this platform)\n");
        return;
    }

    AppSettings a;
    a.load_global();   // 触发迁移

    CHECK(fs::exists(dir / "settings.toml"));
    CHECK(fs::exists(dir / "settings.ini.bak"));
    CHECK(!fs::exists(dir / "settings.ini"));   // 改名保留，不是删除
    CHECK(a.page_mode == 1);
    CHECK(a.ui_lang == 2);
    CHECK(!a.enableCSS);
    CHECK(a.enableJS);
    CHECK(a.autoscroll_px == 42);
    CHECK(a.comic_rtl && !a.comic_fit_width);
    CHECK(a.font_size == 19);
    CHECK(a.line_height == 1.75f);
    CHECK(a.font_name == "SimSun");
    CHECK(a.document_width == 700);
    CHECK(a.first_line_indent_em == 2.25f);
    CHECK(a.text_align_justify);
    CHECK(a.body_font_override);
    CHECK(a.theme_id == 4);
    CHECK(a.win_x == 13 && a.win_y == 24 && a.win_w == 900 && a.win_h == 640 && a.win_maximized);
    CHECK(!a.status_item_visible("info"));
    CHECK(!a.status_item_visible("progress"));
    CHECK(!a.status_item_visible("format"));
    CHECK(a.status_item_visible("current"));   // 未记录项默认显示
    CHECK(static_cast<int>(a.background_color.r * 255.0f + 0.5f) == 10);

    // 迁移后再次加载：TOML 优先，值不变
    AppSettings b;
    b.load_global();
    verify_all(a, b);

    // .bak 保留原始内容（备份语义）
    {
        const std::string bak8 = (dir / "settings.ini.bak").lexically_normal().generic_string();
        FILE* f = plat::fopen_utf8(bak8, "rb");
        if (f) {
            char buf[512] = {};
            const size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
            std::fclose(f);
            CHECK(n == std::strlen(old_ini));
            CHECK(std::string(buf, n) == old_ini);
        } else {
            CHECK(false);
        }
    }
    std::printf("[MIGRATION] %s\n", g_fail == 0 ? "OK" : "FAIL");
}

// 迁移实测：把真实 settings.ini 副本放进隔离目录 → 触发 load → 逐段打印/核对。
// 用法：test_settings_toml <real-settings.ini 路径>（CTest 不传参，走常规用例）
static int real_ini_check(const char* src)
{
    std::printf("[REAL-INI] source: %s\n", src);
    const fs::path dir = test_dir("sr_settings_toml_real_ini");
    set_settings_dir(dir);
    std::error_code ec;
    fs::copy_file(fs::path(src), dir / "settings.ini",
                  fs::copy_options::overwrite_existing, ec);
    if (ec) { std::printf("FAIL: copy_file: %s\n", ec.message().c_str()); return 1; }

    const std::string ini8 = (dir / "settings.ini").lexically_normal().generic_string();
    plat::LegacyIni probe;
    if (!plat::read_legacy_ini(ini8, probe) || !probe.present) {
        std::printf("[REAL-INI] SKIP (no legacy INI engine on this platform)\n");
        return 0;
    }

    AppSettings s;
    s.load_global();
    CHECK(fs::exists(dir / "settings.toml"));
    CHECK(fs::exists(dir / "settings.ini.bak"));
    CHECK(!fs::exists(dir / "settings.ini"));

    std::printf("[view] night=%d page=%d ui=%d preset=%d css=%d js=%d autoscroll=%d\n",
        s.night_mode, s.page_mode, s.ui_lang, s.page_preset,
        s.enableCSS ? 1 : 0, s.enableJS ? 1 : 0, s.autoscroll_px);
    std::printf("[comic] rtl=%d fit=%d\n", s.comic_rtl ? 1 : 0, s.comic_fit_width ? 1 : 0);
    std::printf("[typography] size=%d lh=%.2f width=%d font=%s\n",
        s.font_size, static_cast<double>(s.line_height), s.document_width, s.font_name.c_str());
    std::printf("[window] %d,%d,%d,%d max=%d\n",
        s.win_x, s.win_y, s.win_w, s.win_h, s.win_maximized ? 1 : 0);
    std::printf("[theme] id=%d\n", s.theme_id);
    std::printf("[statusbar] info=%d progress=%d format=%d current=%d\n",
        s.status_item_visible("info") ? 1 : 0,
        s.status_item_visible("progress") ? 1 : 0,
        s.status_item_visible("format") ? 1 : 0,
        s.status_item_visible("current") ? 1 : 0);

    // TOML 再读一次，确认迁移落盘值与内存一致
    AppSettings again;
    again.load_global();
    verify_all(s, again);
    std::printf("[REAL-INI] %s (failures=%d)\n", g_fail == 0 ? "OK" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}

int main(int argc, char** argv)
{
    if (argc > 1) return real_ini_check(argv[1]);
    test_roundtrip();
    test_defaults();
    test_migration();
    std::printf("TEST_SETTINGS_TOML: %s (failures=%d)\n", g_fail == 0 ? "ALL PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}
