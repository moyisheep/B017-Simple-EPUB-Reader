// toml++ MSVC 14.29 兼容性预研：解析+类型访问+序列化写回
#include <toml.hpp>
#include <cstdio>
#include <string>

int main()
{
    // 1. 解析样例（模拟 settings.toml 结构）
    std::string sample = R"([view]
night_mode = 0
page_mode = 1

[typography]
font_size = 16
line_height = 1.5
font_name = "Georgia"

[statusbar]
show_progress = true
show_font = false
)";
    auto tbl = toml::parse(sample);
    auto fs = tbl["typography"]["font_size"].value_or<int>(0);
    auto lh = tbl["typography"]["line_height"].value_or<float>(0.f);
    auto fn = tbl["typography"]["font_name"].value_or<std::string>("");
    auto pm = tbl["view"]["page_mode"].value_or<int>(-1);
    std::printf("font_size=%d line_height=%.2f font=%s page_mode=%d\n", fs, (double)lh, fn.c_str(), pm);
    if (fs != 16 || lh < 1.499f || lh > 1.501f || fn != "Georgia" || pm != 1) { std::printf("PARSE FAIL\n"); return 1; }

    // 2. 修改+序列化写回（save_global 场景）
    tbl["typography"]["font_size"] = 20;
    tbl["statusbar"]["show_font"] = true;
    std::string out = toml::default_formatter::format(tbl);
    std::printf("serialized %zu bytes\n", out.size());
    auto re = toml::parse(out);
    if (re["typography"]["font_size"].value_or<int>(0) != 20 || !re["statusbar"]["show_font"].value_or(false))
    { std::printf("ROUNDTRIP FAIL\n"); return 1; }

    // 3. 中文字符串（书名/路径类键值）
    auto tbl2 = toml::parse(std::string("[t]\nbook = \"物理学史\"\n"));
    auto bk = tbl2["t"]["book"].value_or<std::string>("");
    std::printf("book_bytes=%zu\n", bk.size());   // 物学史 = 9 UTF-8 字节
    if (bk.size() != 9) { std::printf("UTF8 FAIL\n"); return 1; }

    std::printf("TOMLPP MSVC COMPAT: ALL PASS\n");
    return 0;
}
