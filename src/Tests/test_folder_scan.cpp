// F12：文件夹递归扫描回归（白名单、递归/非递归、不存在目录容错）。
#include "../App/FolderScan.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

static void touch(const fs::path& p)
{
    std::ofstream f(p, std::ios::binary);
    f << "x";
}

int main()
{
    using namespace folder_scan;

    // C++20 下 fs::path::u8string() 返回 u8string，统一转 std::string。
    auto u8 = [](const fs::path& p) {
        const auto s = p.u8string();
        return std::string(reinterpret_cast<const char*>(s.data()), s.size());
    };

    CHECK(is_supported("C:/b.epub"));
    CHECK(is_supported("C:/B.TXT"));
    CHECK(!is_supported("C:/a.jpg"));
    CHECK(!is_supported(""));

    const fs::path root = fs::temp_directory_path() / "sr_e2_folder_scan";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "sub", ec);
    touch(root / "a.epub");
    touch(root / "b.txt");
    touch(root / "c.jpg");
    touch(root / "sub" / "d.mobi");

    // 递归：命中 epub/txt/mobi，排除 jpg。
    auto all = scan(u8(root));
    CHECK(all.size() == 3);
    bool hasEpub = false, hasMobi = false, hasTxt = false, hasJpg = false;
    for (const auto& p : all) {
        if (((p).size() >= 6 && (p).compare((p).size() - 6, 6, "a.epub") == 0)) hasEpub = true;
        if (((p).size() >= 6 && (p).compare((p).size() - 6, 6, "d.mobi") == 0)) hasMobi = true;
        if (((p).size() >= 5 && (p).compare((p).size() - 5, 5, "b.txt") == 0)) hasTxt = true;
        if (((p).size() >= 5 && (p).compare((p).size() - 5, 5, "c.jpg") == 0)) hasJpg = true;
    }
    CHECK(hasEpub && hasMobi && hasTxt && !hasJpg);

    // 非递归：仅顶层 a.epub/b.txt（sub/d.mobi 不命中）。
    Options opt;
    opt.recursive = false;
    auto top = scan(u8(root), opt);
    CHECK(top.size() == 2);

    // 不存在目录返回空，不抛异常。
    CHECK(scan(u8(root / "no-such-dir")).empty());
    CHECK(scan("").empty());

    fs::remove_all(root, ec);

    if (g_fail == 0) { std::printf("test_folder_scan: ALL PASS\n"); return 0; }
    std::printf("test_folder_scan: %d FAILURE(S)\n", g_fail);
    return 1;
}
