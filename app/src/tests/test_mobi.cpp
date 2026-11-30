// T3：MOBI/AZW/AZW3 独立 CTest 链路。
// 扫描 testdata 下真实样本（.mobi/.azw/.azw3），断言可打开、spine 非空、
// 首章可取；样本缺失时打印 SKIP 并以 0 退出（CTest 视为通过，不依赖大样本入库）。
// 另对截断样本做干净失败回归（不得崩溃/抛异常）。
#include "mobi_book.h"
#include "book.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <cstdint>

namespace {
int g_fail = 0, g_pass = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); ++g_fail; } else ++g_pass;
}
std::string testdata_dir(int argc, char** argv) {
    if (argc > 1 && argv[1] && *argv[1]) return argv[1];
    if (const char* e = std::getenv("SR_TESTDATA_DIR")) return e;
    return "../../testdata";
}
bool ends_with_ci(const std::string& s, const char* suf) {
    size_t n = std::char_traits<char>::length(suf);
    if (s.size() < n) return false;
    for (size_t i = 0; i < n; ++i) {
        char a = s[s.size() - n + i], b = suf[i];
        if (a >= 'A' && a <= 'Z') a = char(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = char(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}
std::string find_first(const std::string& dir, const std::vector<const char*>& exts) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!fs::exists(dir, ec)) return {};
    for (const auto& e : fs::directory_iterator(dir, ec)) {
        if (!e.is_regular_file()) continue;
        const std::string name = e.path().filename().string();
        for (const char* x : exts) if (ends_with_ci(name, x)) return e.path().string();
    }
    return {};
}
bool copy_prefix(const std::string& src, const std::string& dst, size_t n) {
    std::ifstream in(src, std::ios::binary);
    if (!in) return false;
    std::vector<uint8_t> buf(n);
    in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(n));
    std::ofstream out(dst, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(reinterpret_cast<const char*>(buf.data()), static_cast<std::streamsize>(in.gcount()));
    return true;
}
} // namespace

int main(int argc, char** argv) {
    const std::string td = testdata_dir(argc, argv);
    const std::string sample = find_first(td, {".mobi", ".azw3", ".azw"});
    if (sample.empty()) {
        std::printf("test_mobi: SKIP (no mobi/azw sample under %s)\n", td.c_str());
        return 0;
    }
    std::printf("test_mobi: using %s\n", sample.c_str());

    mobi::MobiBook book;
    check(book.load(sample), "MOBI/AZW load succeeds");
    check(!book.get_spine().empty(), "MOBI spine non-empty");
    if (!book.get_spine().empty()) {
        const std::string href = book.get_spine()[0].href;
        const std::string html = book.get_string(href);
        check(!html.empty(), "MOBI first chapter get_string non-empty");
    }
    check(!book.get_title().empty(), "MOBI title parsed");

    // 截断样本：必须干净返回 false，不得崩溃
    namespace fs = std::filesystem;
    const std::string trunc = (fs::temp_directory_path() / "sr_mobi_trunc.mobi").string();
    if (copy_prefix(sample, trunc, 256)) {
        mobi::MobiBook bad;
        check(!bad.load(trunc), "truncated MOBI rejected cleanly");
    }

    if (g_fail) { std::printf("test_mobi: %d FAILED\n", g_fail); return 1; }
    std::printf("test_mobi: %d checks passed\n", g_pass);
    return 0;
}
