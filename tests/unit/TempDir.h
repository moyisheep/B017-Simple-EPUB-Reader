#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>

// 测试临时产物一律落「工作区内」：<工作区>/.build/_testtmp/<用例>/，用例结束自清并断言。
//
// 硬边界（CREW.md）：禁止系统临时目录（那在工作区外）。全仓唯一允许解析临时根目录的
// 地方就是本文件；`src/Tests/check_test_tmp_bounds.py` 会 grep 整个 tests/ 目录并把
// 任何其他写法判为失败（已挂 ctest），所以"下次谁再写回去"是机器抓，不靠人记。
//
// 根目录解析：SR_TEST_TMP_DIR（显式指定）→ 否则从 cwd 向上找含 .build 的目录
// （= 仓库根）。**两条都不成时硬失败退出（exit 2），绝不退到系统临时目录**——那等于
// 把刚修好的工作区边界又放开。
namespace sr_test {

namespace detail {

// 向上找含 .build 的目录（= 仓库根）。ctest 从构建树 / 仓库根 / tests/ 启动都能找到。
inline std::filesystem::path find_workspace(const std::filesystem::path& start) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path d = start;
    for (int i = 0; i < 24; ++i) {
        if (!d.empty() && fs::exists(d / ".build", ec)) return d;
        const fs::path up = d.parent_path();
        if (up.empty() || up == d) break;
        d = up;
    }
    return std::filesystem::path();
}

inline std::filesystem::path resolve_base() {
    namespace fs = std::filesystem;
    if (const char* env = std::getenv("SR_TEST_TMP_DIR")) {
        if (env[0] != '\0') return fs::path(env);
    }
    std::error_code ec;
    const fs::path cwd = fs::current_path(ec);
    if (!ec) {
        const fs::path ws = find_workspace(cwd);
        if (!ws.empty()) return ws / ".build" / "_testtmp";
    }
    std::fprintf(stderr,
                 "[FATAL] sr_test: no workspace found (no ancestor of cwd contains .build), "
                 "cwd=%s; test temp root must stay inside the workspace "
                 "(.build/_testtmp/). Set SR_TEST_TMP_DIR to a workspace path if you must "
                 "start from elsewhere.\n",
                 cwd.string().c_str());
    std::fflush(stderr);
    std::exit(2);   // 硬失败：不退回系统临时目录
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
