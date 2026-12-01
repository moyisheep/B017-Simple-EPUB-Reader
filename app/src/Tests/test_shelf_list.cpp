// G1：书架书目过滤回归（失效路径/空串/重复/目录剔除；与 MRU 去重；顺序保留）。
#include "../Home/ShelfList.h"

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
    using namespace shelf_list;

    // C++20 下 fs::path::u8string() 返回 u8string，统一转 std::string。
    auto u8 = [](const fs::path& p) {
        const auto s = p.u8string();
        return std::string(reinterpret_cast<const char*>(s.data()), s.size());
    };

    const fs::path root = fs::temp_directory_path() / "sr_e2_shelf_list";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "sub", ec);
    touch(root / "a.epub");
    touch(root / "b.txt");

    const std::string a = u8(root / "a.epub");
    const std::string b = u8(root / "b.txt");

    // shelf：有效 a、有效 b、缺失、空串、重复 a、目录；mru：b（应被去重）。
    std::vector<std::string> shelf = { a, b, u8(root / "missing.epub"), "", a, u8(root / "sub") };
    std::vector<std::string> mru = { b };

    const auto out = filter(shelf, mru);
    CHECK(out.size() == 1);
    if (out.size() == 1) {
        CHECK(out[0].path == a);
        CHECK(out[0].name == "a.epub");
    }

    // 空 shelf 与空 mru 均返回空，不抛异常。
    CHECK(filter({}, {}).empty());
    CHECK(filter({ u8(root / "nope.mobi") }, {}).empty());

    fs::remove_all(root, ec);

    if (g_fail == 0) { std::printf("test_shelf_list: ALL PASS\n"); return 0; }
    std::printf("test_shelf_list: %d FAILURE(S)\n", g_fail);
    return 1;
}
