// S2 回归：设置文件损坏必须「回默认值 + 原文件留档 + 留痕」。
//
// 锁定语义：
//   1) 截断/非法 TOML → settingsRecovered=true、`setting.toml.bad-<时间戳>` 存在且非零字节、
//      字段回到默认值、stderr 有一行 [settings] 痕迹；
//   2) 类型错（font_size 写成字符串）→ 只有那一项回落默认，其余保留，且键路径被记下来；
//   3) 阴性对照：健康配置**不许**产生任何 .bad- 文件，也不许记 mismatch。

#include "TempDir.h"
#include "../App/AppSettings.h"
#include "../Platform/Platform.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

static fs::path fresh_dir(const char* name)
{
    fs::path dir = sr_test::temp_root(name);
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    plat::set_env("SR_SETTINGS_DIR", dir.lexically_normal().generic_string().c_str());
    return dir;
}

static void write_file(const fs::path& p, const std::string& text)
{
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f.write(text.data(), static_cast<std::streamsize>(text.size()));
}

static std::vector<std::string> bad_archives(const fs::path& dir)
{
    std::vector<std::string> out;
    for (const auto& e : fs::directory_iterator(dir)) {
        const std::string name = e.path().filename().string();
        if (name.rfind("setting.toml.bad-", 0) == 0) out.push_back(name);
    }
    return out;
}

static std::string capture_stderr_load(AppSettings& s)
{
    std::ostringstream captured;
    std::streambuf* old = std::cerr.rdbuf(captured.rdbuf());
    s.load_global();
    std::cerr.rdbuf(old);
    return captured.str();
}

int main()
{
    // ---- 1) 截断的 TOML ----
    {
        const fs::path dir = fresh_dir("s2_truncated");
        // 一份「本来有非默认值」的配置，截断到一半
        const std::string good =
            "[typography]\nfont_size = 30\n[view]\ntooltip_delay_ms = 900\n";
        write_file(dir / "setting.toml", good.substr(0, good.size() / 2));

        AppSettings s;
        const std::string err = capture_stderr_load(s);
        CHECK(s.settingsRecovered);
        CHECK(!s.settingsArchiveName.empty());
        const std::vector<std::string> archives = bad_archives(dir);
        CHECK(archives.size() == 1);
        if (archives.size() == 1) {
            CHECK(fs::file_size(dir / archives.front()) > 0);      // 非零字节
            CHECK(archives.front() == s.settingsArchiveName);
        }
        CHECK(err.find("[settings]") != std::string::npos);         // 留痕
        CHECK(err.find("archived=") != std::string::npos);
        // 回默认值：默认 font_size 由构造函数给出，这里用「默认构造」对照而不是硬编码数字
        const AppSettings defaults;
        CHECK(s.font_size == defaults.font_size);
    }

    // ---- 2) 类型错：只有那一项回落，其余保留 ----
    {
        const fs::path dir = fresh_dir("s2_wrong_type");
        write_file(dir / "setting.toml",
                   "[typography]\nfont_size = \"sixteen\"\n"
                   "[view]\ntooltip_delay_ms = 777\n");

        AppSettings s;
        const std::string err = capture_stderr_load(s);
        CHECK(!s.settingsRecovered);                                // 不是「解析失败」
        CHECK(bad_archives(dir).empty());
        CHECK(s.tooltip_delay_ms == 777);                            // 其余键保留
        const AppSettings defaults;
        CHECK(s.font_size == defaults.font_size);                    // 坏键回落默认
        bool sawKey = false;
        for (const auto& k : s.settingsTypeMismatches)
            if (k == "typography.font_size") sawKey = true;
        CHECK(sawKey);                                               // 键路径被记下
        CHECK(err.find("type mismatch") != std::string::npos);       // 留痕
    }

    // ---- 3) 阴性对照：健康配置不许留档、不许记 mismatch ----
    {
        const fs::path dir = fresh_dir("s2_healthy");
        write_file(dir / "setting.toml",
                   "[typography]\nfont_size = 27\n[view]\ntooltip_delay_ms = 555\n");

        AppSettings s;
        const std::string err = capture_stderr_load(s);
        CHECK(!s.settingsRecovered);
        CHECK(s.settingsTypeMismatches.empty());
        CHECK(bad_archives(dir).empty());
        CHECK(err.find("[settings]") == std::string::npos);
        CHECK(s.tooltip_delay_ms == 555);                            // 正常加载真的生效
        CHECK(s.font_size == 27);
    }

    if (g_fail == 0) std::printf("settings_recovery: OK\n");
    return g_fail == 0 ? 0 : 1;
}
