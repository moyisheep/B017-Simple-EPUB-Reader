// ============================================================
// test_font_face_lifetime.cpp —— 私有字面所有权回归（render 域）
//
// 缺陷（2026-12-18 崩溃转储 sr_crash_20261218-1214/1216）：
//   EPUB 内嵌 @font-face 走 sync_private_fonts()：先 clear_private_fonts()（字面转入
//   retired_faces 保活），随后又把同一份字体重新登记进 private_fonts。两个容器同时
//   持有同一个 FT_Face（memory_face 按内容哈希复用字面）。退出时 ~FontLibrary 逐容器
//   FT_Done_Face，同一字面被释放两次，第二次访问已释放内存
//   → freetype.dll!FT_Done_Face 访问违例，进程在关闭时崩溃。
//
// 契约：每个 FT_Face 只释放一次；release_all() 幂等，可重复调用。
// ============================================================
#include "../Render/SdlFont.h"
#include "../Render/SdlMetrics.h"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#ifndef SR_TESTDATA_DIR
#define SR_TESTDATA_DIR "data"
#endif

static int g_fail = 0;

static void check(bool ok, const char* what)
{
    if (ok) std::printf("[PASS] %s\n", what);
    else { std::printf("[FAIL] %s\n", what); ++g_fail; }
}

static std::vector<std::uint8_t> read_file(const std::string& path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) return {};
    return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(f)),
                                     std::istreambuf_iterator<char>());
}

int main(int argc, char** argv)
{
    const std::string data_dir = argc > 1 ? argv[1] : SR_TESTDATA_DIR;
    const std::string font_path = data_dir + "/fonts/STIXGeneral-Regular.otf";
    const std::vector<std::uint8_t> font = read_file(font_path);
    check(!font.empty(), "测试字体可读取（data/fonts/STIXGeneral-Regular.otf）");
    if (font.empty()) {
        std::printf("test_font_face_lifetime: 1 FAILED（缺字体样本）\n");
        return 1;
    }

    // 场景 1：一章的登记循环——登记 → clear（字面转退役）→ 同字面重新登记。
    // 结束后同一 FT_Face 同时被 private_fonts 与 retired_faces 引用。
    for (int chapter = 0; chapter < 3; ++chapter) {
        auto metrics = render::create_metrics();
        check(metrics->add_private_font_memory(font.data(), font.size()),
              "私有字体登记成功");
        metrics->clear_private_fonts();
        check(metrics->add_private_font_memory(font.data(), font.size()),
              "退役后同字面重新登记成功");
    }

    // 场景 2：邻章预排版（另一 metrics 实例）重复登记同一份字体字节。
    {
        auto neighbor = render::create_metrics();
        neighbor->add_private_font_memory(font.data(), font.size());
        neighbor->add_private_font_memory(font.data(), font.size());
    }

    // 释放：每个字面只应被 FT_Done_Face 一次；重复调用必须是空操作。
    render::sdl_detail::font_library().release_all();
    render::sdl_detail::font_library().release_all();

    if (g_fail) {
        std::printf("test_font_face_lifetime: %d FAILED\n", g_fail);
        return 1;
    }
    std::printf("test_font_face_lifetime: ok\n");
    return 0;
}
