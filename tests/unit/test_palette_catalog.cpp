// A1-2 命令面板中性目录回归：空查询全列 / ASCII 大小写不敏感子串命中 / 无命中 /
// 目录完整性（壳层 + 语义命令全覆盖；id 唯一；文案键/分类键非空）。
// 条数一律从 palette::shell_count()/cmd_count() 取，不写死常量。
#define NOMINMAX
#include "../App/PaletteCatalog.h"

#include <cstdio>
#include <set>
#include <string>
#include <vector>

namespace {
int g_fail = 0;
int g_pass = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); ++g_fail; }
    else ++g_pass;
}
}

int main()
{
    const auto all = palette::all();

    // ---- 1. 空查询返回全表（目录原序，条数一致） ----
    {
        const auto empty = palette::query("");
        check(empty.size() == all.size(), "empty query returns full table");
        // 条数不写死常量：从注册表 API 取（606bc977 删掉「图片窗」入口后，写死的 47 变成
        // 永假断言，而 stale 二进制又把这条红盖了很久——见批报「陈旧测试二进制」一节的教训）。
        check(empty.size() == palette::shell_count() + palette::cmd_count(),
              "catalog total = shell_count + cmd_count");
        check(palette::shell_count() > 0 && palette::cmd_count() > 0,
              "both kinds non-empty");
    }

    // ---- 2. 子串命中：ASCII 大小写不敏感 ----
    {
        const auto font = palette::query("font");
        check(!font.empty(), "substring 'font' hits font-related entries");
        bool hasFontBigger = false, hasChooseFont = false;
        for (const auto& e : font) {
            if (e.id == "cmd.font_bigger") hasFontBigger = true;
            if (e.id == "shell.font") hasChooseFont = true;
        }
        check(hasFontBigger, "'font' matches cmd.font_bigger");
        check(hasChooseFont, "'font' matches shell.font (english alias)");

        const auto upper = palette::query("FONT");
        check(upper.size() == font.size(), "case-insensitive: FONT == font");

        const auto zoom = palette::query("zoom");
        check(zoom.size() == 3, "'zoom' hits the three zoom entries");
    }

    // ---- 3. 无命中 ----
    {
        const auto none = palette::query("zzzzqx");
        check(none.empty(), "gibberish query matches nothing");
    }

    // ---- 4. 目录完整性 ----
    {
        {
            std::size_t shells = 0, semantic = 0;
            for (const auto& e : all) (e.kind == palette::Kind::Shell ? shells : semantic)++;
            check(shells == palette::shell_count(), "shell_count matches entry kinds");
            check(semantic == palette::cmd_count(), "cmd_count matches entry kinds");
        }
        // 2026-12-23 SIMP-40：新增 cmd.theme_cycle（Ctrl+T 三套主题循环）⇒ 31 → 32。
        check(palette::cmd_count() == 32, "semantic commands = 32");

        std::set<std::string> ids;
        bool fieldsOk = true, shellOk = true, cmdOk = true;
        for (const auto& e : all) {
            if (e.id.empty() || e.labelKey.empty() || e.categoryKey.empty()) fieldsOk = false;
            if (!e.executable) fieldsOk = false;
            ids.insert(e.id);
            if (e.kind == palette::Kind::Shell) {
                if (e.shellId < 0) shellOk = false;
            } else {
                if (e.shellId != -1) cmdOk = false;
            }
        }
        check(fieldsOk, "every entry has id/labelKey/categoryKey and is executable");
        check(ids.size() == all.size(), "entry ids are unique");
        check(shellOk, "shell entries carry a valid shell id");
        check(cmdOk, "cmd entries carry shellId = -1");

        // 抽样覆盖：代表性壳层命令与语义命令均在目录内。
        const std::set<std::string> must = {
            "shell.open", "shell.home", "shell.exit", "shell.find", "shell.find_full",
            "shell.shot", "shell.prefs", "shell.stats", "shell.font",
            "shell.tab_next", "shell.tab_prev", "shell.tab_close",
            "cmd.font_bigger", "cmd.font_smaller", "cmd.font_reset",
            "cmd.line_up", "cmd.line_down", "cmd.line_reset",
            "cmd.width_up", "cmd.width_down", "cmd.width_reset",
            "cmd.zoom_up", "cmd.zoom_down", "cmd.zoom_reset",
            "cmd.reload", "cmd.night",
            "cmd.theme_cycle", "cmd.theme_light", "cmd.theme_sepia", "cmd.theme_dark",
            "cmd.theme_green", "cmd.theme_contrast",
            "cmd.lang_auto", "cmd.lang_zh", "cmd.lang_en",
            "cmd.toggle_toc", "cmd.toggle_statusbar",
            "cmd.toggle_menubar", "cmd.toggle_scrollbar",
        };
        bool covered = true;
        for (const auto& m : must)
            if (ids.find(m) == ids.end()) { std::printf("missing: %s\n", m.c_str()); covered = false; }
        check(covered, "representative entries present");
    }

    std::printf("palette_catalog: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
