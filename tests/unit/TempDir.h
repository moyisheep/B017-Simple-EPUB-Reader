#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>

// 测试临时产物一律落「工作区内」：<工作区>/.build/_testtmp/<用例>/，用例结束自清并断言。
//
// 硬边界（CREW.md）：禁止 SystemTempDir / GetTempPath / %TEMP% / TMPDIR——那都在工作区外。
// 全仓唯一允许解析临时根目录的地方就是本文件；`src/Tests/check_test_tmp_bounds.py`
// 会 grep 整个 tests/ 目录并把任何其他写法判为失败（已挂 ctest），所以"下次谁再写回去"
// 是机器抓，不靠人记。
//
// 根目录解析顺序：
//   1) 环境变量 SR_TEST_TMP_DIR（调用方显式指定，仍应指向工作区内）；
//   2) 从当前工作目录向上找到含 .build 的目录（= 仓库根）→ <仓库根>/.build/_testtmp；
//   3) 兜底用当前工作目录（ctest 的 cwd 在构建树内，同属工作区）。
namespace sr_test {

namespace detail {

inline std::filesystem::path resolve_base() {
    namespace fs = std::filesystem;
    if (const char* env = std::getenv("SR_TEST_TMP_DIR")) {
        if (env[0] != '\0') return fs::path(env);
    }
    std::error_code ec;
    fs::path d = fs::current_path(ec);
    if (ec) return fs::path(".");
    for (int i = 0; i < 16; ++i) {
        if (fs::exists(d / ".build", ec)) return d / ".build" / "_testtmp";
        const fs::path up = d.parent_path();
        if (up.empty() || up == d) break;
        d = up;
    }
    return fs::current_path(ec) / "_testtmp";
}

}  // namespace detail

inline std::filesystem::path temp_root(const char* case_name) {
    namespace fs = std::filesystem;
    static const fs::path base = detail::resolve_base();
    const fs::path root = base / case_name;
    std::error_code ec;
    fs::create_directories(root, ec);
    return root;
}

// 删除该用例的临时根目录，并把「路径 + 删除前是否存在 + 删除后是否消失 + ec」打到
// stdout：路径必打，用来证明清理对象真的存在过（0 与没跑可区分）。
// 返回 true 表示该目录已不存在。
inline bool cleanup_temp(const char* case_name, const char* test_name) {
    namespace fs = std::filesystem;
    const fs::path root = temp_root(case_name);
    std::error_code ec;
    const bool existed = fs::exists(root, ec);
    fs::remove_all(root, ec);
    const bool gone = !fs::exists(root);
    std::printf("%s: temp root %s existed=%d gone=%d ec=%d\n",
                test_name, root.string().c_str(), existed ? 1 : 0, gone ? 1 : 0, ec.value());
    std::fflush(stdout);
    return gone;
}

}  // namespace sr_test
