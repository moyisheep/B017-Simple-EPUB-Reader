// T4：CHM 链路独立 CTest。
// 扫描 data/ 下真实 .chm 样本，断言可打开、spine 非空、首章可取；
// 样本缺失时 SKIP（CTest 通过）。截断样本干净失败回归。
#include "../Book/CHMBook.h"
#include "../Book/Book.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include "TempDir.h"

namespace {
int g_fail = 0, g_pass = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); ++g_fail; } else ++g_pass;
}
std::string testdata_dir(int argc, char** argv) {
    if (argc > 1 && argv[1] && *argv[1]) return argv[1];
    if (const char* e = std::getenv("SR_TESTDATA_DIR")) return e;
    return "../../data";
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
std::string find_first(const std::string& dir, const char* ext) {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (!fs::exists(dir, ec)) return {};
    for (const auto& e : fs::directory_iterator(dir, ec)) {
        if (e.is_regular_file() && ends_with_ci(e.path().filename().string(), ext))
            return e.path().string();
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

// CTest SKIP_RETURN_CODE（SIMP-73 F1）：缺夹具 / pdfium 未部署 = 跳过。
// 以前这里 return 0，CTest 记 passed ⇒ 没部署的树里 PDF 两条静默全绿。
constexpr int kSkipExit = 77;

int main(int argc, char** argv) {
    const std::string td = testdata_dir(argc, argv);
    const std::string sample = find_first(td, ".chm");
    if (sample.empty()) {
        std::printf("test_chm: SKIP (no .chm sample under %s)\n", td.c_str());
        return kSkipExit;   // CTest SKIP_RETURN_CODE：跳过错列，不算通过
    }
    std::printf("test_chm: using %s\n", sample.c_str());

    CHMBook book;
    check(book.load(sample), "CHM load succeeds");
    check(!book.get_spine().empty(), "CHM spine non-empty");
    if (!book.get_spine().empty()) {
        const std::string href = book.get_spine()[0].href;
        const std::string html = book.get_string(href);
        check(!html.empty(), "CHM first topic get_string non-empty");
    }

    namespace fs = std::filesystem;
    const std::string trunc = (sr_test::temp_root("chm") / "sr_chm_trunc.chm").string();
    if (copy_prefix(sample, trunc, 256)) {
        CHMBook bad;
        check(!bad.load(trunc), "truncated CHM rejected cleanly");
    }

    if (g_fail) { std::printf("test_chm: %d FAILED\n", g_fail); return 1; }
    std::printf("test_chm: %d checks passed\n", g_pass);
    if (!sr_test::cleanup_temp("chm", "test_chm")) {
        std::printf("FAIL: temp artifacts not cleaned\n");
        ++g_fail;
    }
    return 0;
}
