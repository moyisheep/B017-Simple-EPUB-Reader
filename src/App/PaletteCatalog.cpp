// 命令面板中性目录模型实现。目录全集 = 壳层 13 个 IDM_PORT_* 命令 +
// kCmdEntries 语义命令映射表；两处源在 wx_main_portable.cpp 维护，本表与之对齐。

#include "PaletteCatalog.h"

#include <cctype>

namespace palette {

namespace {

std::string ascii_lower(const std::string& s)
{
    std::string out = s;
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool contains_ci(const std::string& hay, const std::string& needle)
{
    if (needle.empty()) return true;
    return ascii_lower(hay).find(needle) != std::string::npos;
}

Entry shell(const std::string& id, const char* labelKey, const char* categoryKey,
            int shellId, const char* shortcut, const char* match)
{
    Entry e;
    e.id = id;
    e.labelKey = labelKey;
    e.categoryKey = categoryKey;
    e.shortcut = shortcut ? shortcut : "";
    e.executable = true;
    e.kind = Kind::Shell;
    e.shellId = shellId;
    e.match = match;
    return e;
}

Entry cmd(const std::string& id, const char* labelKey, const char* categoryKey,
          cmds::Cmd cmd, const char* shortcut, const char* match)
{
    Entry e;
    e.id = id;
    e.labelKey = labelKey;
    e.categoryKey = categoryKey;
    e.shortcut = shortcut ? shortcut : "";
    e.executable = true;
    e.kind = Kind::Cmd;
    e.shellId = -1;
    e.cmd = cmd;
    e.match = match;
    return e;
}

const std::vector<Entry>& table()
{
    static const std::vector<Entry> entries = {
        // ---- 壳层命令（IDM_PORT_*，与 wx_main_portable.cpp 菜单 ID 对齐） ----
        shell("shell.open",       "palette.shell.open",       "palette.cat.file",
              19001, "Ctrl+O",          "open book file"),
        shell("shell.home",       "palette.shell.home",       "palette.cat.file",
              19002, "F6",             "home page"),
        shell("shell.exit",       "palette.shell.exit",       "palette.cat.file",
              19003, "Ctrl+Q",         "exit quit"),
        shell("shell.find",       "palette.shell.find",       "palette.cat.view",
              19004, "Ctrl+F",         "find search chapter"),
        shell("shell.find_full",  "palette.shell.find_full",  "palette.cat.view",
              19015, "Ctrl+Shift+F",    "full book search"),
        shell("shell.shot",       "palette.shell.shot",       "palette.cat.view",
              19006, "",               "screenshot capture"),
        shell("shell.prefs",      "palette.shell.prefs",      "palette.cat.settings",
              19007, "",               "preferences settings"),
        shell("shell.stats",      "palette.shell.stats",      "palette.cat.settings",
              19008, "",               "reading statistics stats"),
        shell("shell.font",       "palette.shell.font",        "palette.cat.settings",
              19011, "",               "choose font family"),
        shell("shell.tab_next",   "palette.shell.tab_next",   "palette.cat.tabs",
              19012, "Ctrl+Tab",        "next tab"),
        shell("shell.tab_prev",   "palette.shell.tab_prev",   "palette.cat.tabs",
              19013, "Ctrl+Shift+Tab",  "previous tab"),
        shell("shell.tab_close",  "palette.shell.tab_close",  "palette.cat.tabs",
              19014, "Ctrl+W",          "close tab"),
        // 帮助组（文件菜单书籍信息 / 帮助菜单快捷键与关于；静墨 IA 后补全目录）。
        shell("shell.bookinfo",   "palette.shell.bookinfo",   "palette.cat.file",
              19017, "",               "book information format details"),
        shell("shell.keyhelp",    "palette.shell.keyhelp",    "palette.cat.settings",
              19020, "",               "keyboard shortcuts help keys"),
        shell("shell.about",      "palette.shell.about",      "palette.cat.settings",
              19114, "",               "about version license"),

        // ---- 语义命令（kCmdEntries 映射表，与 wx_main_portable.cpp 对齐） ----
        cmd("cmd.font_bigger",   "palette.cmd.font_bigger",   "palette.cat.layout",
            cmds::Cmd::FontBigger,   "Ctrl+=",  "font bigger increase size"),
        cmd("cmd.font_smaller",  "palette.cmd.font_smaller",  "palette.cat.layout",
            cmds::Cmd::FontSmaller,  "Ctrl+-",  "font smaller decrease size"),
        cmd("cmd.font_reset",    "palette.cmd.font_reset",    "palette.cat.layout",
            cmds::Cmd::FontReset,    "",         "font reset size"),
        cmd("cmd.line_up",       "palette.cmd.line_up",       "palette.cat.layout",
            cmds::Cmd::LineHeightUp,   "",       "line height increase"),
        cmd("cmd.line_down",     "palette.cmd.line_down",     "palette.cat.layout",
            cmds::Cmd::LineHeightDown, "",       "line height decrease"),
        cmd("cmd.line_reset",    "palette.cmd.line_reset",    "palette.cat.layout",
            cmds::Cmd::LineHeightReset, "",      "line height reset"),
        cmd("cmd.width_up",      "palette.cmd.width_up",      "palette.cat.layout",
            cmds::Cmd::WidthBigger,   "",        "width increase"),
        cmd("cmd.width_down",    "palette.cmd.width_down",    "palette.cat.layout",
            cmds::Cmd::WidthSmaller,  "",        "width decrease"),
        cmd("cmd.width_reset",   "palette.cmd.width_reset",   "palette.cat.layout",
            cmds::Cmd::WidthReset,    "",        "width reset"),
        cmd("cmd.zoom_up",       "palette.cmd.zoom_up",       "palette.cat.layout",
            cmds::Cmd::ZoomBigger,    "",        "zoom in magnify"),
        cmd("cmd.zoom_down",     "palette.cmd.zoom_down",     "palette.cat.layout",
            cmds::Cmd::ZoomSmaller,   "",        "zoom out shrink"),
        cmd("cmd.zoom_reset",    "palette.cmd.zoom_reset",    "palette.cat.layout",
            cmds::Cmd::ZoomReset,     "",        "zoom reset"),
        cmd("cmd.reload",        "palette.cmd.reload",        "palette.cat.view",
            cmds::Cmd::Reload,         "F5",     "relayout reload refresh"),
        cmd("cmd.night",         "palette.cmd.night",         "palette.cat.theme",
            cmds::Cmd::NightMode,      "",        "night mode dark toggle"),
        cmd("cmd.theme_light",   "palette.cmd.theme_light",   "palette.cat.theme",
            cmds::Cmd::ThemeLight,     "",       "theme light day"),
        cmd("cmd.theme_sepia",   "palette.cmd.theme_sepia",   "palette.cat.theme",
            cmds::Cmd::ThemeSepia,      "",       "theme sepia brown"),
        cmd("cmd.theme_dark",     "palette.cmd.theme_dark",   "palette.cat.theme",
            cmds::Cmd::ThemeDark,       "",      "theme dark night"),
        cmd("cmd.theme_green",   "palette.cmd.theme_green",   "palette.cat.theme",
            cmds::Cmd::ThemeGreen,      "",      "theme green"),
        cmd("cmd.theme_contrast","palette.cmd.theme_contrast","palette.cat.theme",
            cmds::Cmd::ThemeContrast,   "",      "theme contrast high"),
        cmd("cmd.theme_cycle",   "palette.cmd.theme_cycle",   "palette.cat.theme",
            cmds::Cmd::ThemeCycle,      "Ctrl+T", "theme cycle switch paper sepia ink"),
        cmd("cmd.lang_auto",      "palette.cmd.lang_auto",     "palette.cat.lang",
            cmds::Cmd::LangAuto,        "",      "language auto system"),
        cmd("cmd.lang_zh",        "palette.cmd.lang_zh",      "palette.cat.lang",
            cmds::Cmd::LangZh,          "",      "language chinese zh"),
        cmd("cmd.lang_en",        "palette.cmd.lang_en",      "palette.cat.lang",
            cmds::Cmd::LangEn,          "",      "language english en"),
        cmd("cmd.toggle_toc",     "palette.cmd.toggle_toc",    "palette.cat.panel",
            cmds::Cmd::ToggleToc,       "",      "toggle toc panel outline"),
        cmd("cmd.toggle_statusbar","palette.cmd.toggle_statusbar","palette.cat.panel",
            cmds::Cmd::ToggleStatusBar, "",      "toggle status bar"),
        cmd("cmd.toggle_menubar", "palette.cmd.toggle_menubar","palette.cat.panel",
            cmds::Cmd::ToggleMenuBar,   "Ctrl+M", "toggle menu bar"),
        cmd("cmd.toggle_scrollbar","palette.cmd.toggle_scrollbar","palette.cat.panel",
            cmds::Cmd::ToggleScrollbar, "",      "toggle scroll bar"),
        // 分页设计 A4：页布局四模式（与菜单单选组 5131-5134 同源接线）。
        cmd("cmd.layout_single",  "palette.cmd.layout_single",  "palette.cat.view",
            cmds::Cmd::LayoutSingle,   "",      "page layout single 单页"),
        cmd("cmd.layout_facing",  "palette.cmd.layout_facing",  "palette.cat.view",
            cmds::Cmd::LayoutFacing,   "",      "page layout facing two page 双页"),
        cmd("cmd.layout_book",    "palette.cmd.layout_book",    "palette.cat.view",
            cmds::Cmd::LayoutBookView, "",      "page layout book view 书籍视图 封面"),
        cmd("cmd.layout_comic",   "palette.cmd.layout_comic",   "palette.cat.view",
            cmds::Cmd::LayoutComic,    "",      "page layout comic manga 漫画模式 右开"),
        // 分页设计 B：连续显示（与四模式正交的布尔轴）。
        cmd("cmd.continuous",     "palette.cmd.continuous",     "palette.cat.view",
            cmds::Cmd::ViewContinuous, "",      "continuous 连续显示 滚动 分页"),
    };
    return entries;
}

} // namespace

const std::vector<Entry>& all() { return table(); }

std::vector<Entry> query(const std::string& text)
{
    const std::string needle = ascii_lower(text);
    std::vector<Entry> out;
    for (const auto& e : table()) {
        if (needle.empty() ||
            contains_ci(e.id, needle) ||
            contains_ci(e.match, needle))
            out.push_back(e);
    }
    return out;  // 保持目录原序（稳定）
}

std::size_t shell_count()
{
    std::size_t n = 0;
    for (const auto& e : table()) if (e.kind == Kind::Shell) ++n;
    return n;
}

std::size_t cmd_count()
{
    std::size_t n = 0;
    for (const auto& e : table()) if (e.kind == Kind::Cmd) ++n;
    return n;
}

} // namespace palette
