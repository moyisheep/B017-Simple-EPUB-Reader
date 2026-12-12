// F15：快捷键帮助汇总回归（默认/覆盖/显式禁用）。
#include "../App/ShortcutHelp.h"

#include <cstdio>
#include <map>
#include <string>
#include <vector>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

int main()
{
    using namespace shortcut_help;
    std::vector<Entry> entries = {
        {"open", "Ctrl+O", "dlg.prefs.keys.open"},
        {"menubar", "F11", "dlg.prefs.keys.menubar"},
        {"palette", "Ctrl+K", "dlg.prefs.keys.palette"},
        {"none", "", "dlg.prefs.keys.none"},
    };
    std::map<std::string, std::string> ov = {
        {"open", "Ctrl+Shift+O"},   // 自定义覆盖
        {"menubar", ""},           // 显式禁用
    };
    auto rows = build(entries, ov);
    CHECK(rows.size() == 4);

    CHECK(rows[0].gesture == "Ctrl+Shift+O" && rows[0].customized && !rows[0].disabled);
    CHECK(rows[1].gesture.empty() && rows[1].customized && rows[1].disabled);
    CHECK(rows[2].gesture == "Ctrl+K" && !rows[2].customized && !rows[2].disabled);
    CHECK(rows[3].gesture.empty() && !rows[3].customized && !rows[3].disabled);

    // 空输入不崩。
    CHECK(build({}, ov).empty());

    if (g_fail == 0) { std::printf("test_shortcut_help: ALL PASS\n"); return 0; }
    std::printf("test_shortcut_help: %d FAILURE(S)\n", g_fail);
    return 1;
}
