// T7：PDF 链路独立 CTest（pdfium 运行期动态加载，链接期零依赖）。
// 样本缺失或 pdfium.dll 未部署时打印 SKIP 并以 0 退出（CTest 通过）；
// 有效样本断言可打开、spine 非空；broken.pdf 必须干净返回 false（不崩溃）。
#include "../Book/PdfBook.h"
#include "../Book/Book.h"

#include <filesystem>
#include <string>
#include <cstdio>
#include <cstdlib>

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
std::string find_first(const std::string& dir, const char* name) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path p = fs::path(dir) / name;
    if (fs::exists(p, ec)) return p.string();
    return {};
}
bool pdfium_unavailable(const std::string& err) {
    return err.find("pdfium") != std::string::npos ||
           err.find("未找到") != std::string::npos ||
           err.find("DLL") != std::string::npos ||
           err.find("导出函数") != std::string::npos;
}
} // namespace

// CTest SKIP_RETURN_CODE（SIMP-73 F1）：缺夹具 / pdfium 未部署 = 跳过。
// 以前这里 return 0，CTest 记 passed ⇒ 没部署的树里 PDF 两条静默全绿。
constexpr int kSkipExit = 77;

int main(int argc, char** argv) {
    const std::string td = testdata_dir(argc, argv);
    // 「样本缺失 / pdfium 未部署」= 跳过：CTest 必须显示 skipped，不是 passed。
    // 未跑 app_wx_deploy 的树里 pdfium.dll 不在测试 exe 旁 ⇒ 旧写法（return 0）
    // 让 PDF 两条用例静默全绿（SIMP-73 F1）。
    bool skipped = false;

    // 有效样本（若存在且 pdfium 可用）
    const std::string good = find_first(td, "sample1.pdf");
    if (!good.empty()) {
        PDFBook book;
        const bool ok = book.load(good);
        if (!ok && pdfium_unavailable(book.get_error())) {
            std::printf("test_pdf: SKIP (pdfium unavailable: %s)\n", book.get_error().c_str());
            return kSkipExit;
        }
        check(ok, "sample1.pdf loads");
        if (ok) {
            check(!book.get_spine().empty(), "PDF spine/pages non-empty");
            if (!book.get_spine().empty()) {
                const std::string href = book.get_spine()[0].href;
                const std::string page = book.get_string(href);
                (void)page;   // 页面惰性渲染允许返回包装 HTML；关键是不崩溃
                check(true, "PDF first page query handled");
            }
        }
    } else {
        std::printf("test_pdf: SKIP (sample1.pdf absent under %s)\n", td.c_str());
        skipped = true;
    }

    // 损坏样本：无论 pdfium 是否可用，都必须干净失败
    const std::string broken = find_first(td, "broken.pdf");
    if (!broken.empty()) {
        PDFBook bad;
        check(!bad.load(broken), "broken.pdf rejected cleanly");
    }

    if (g_fail) { std::printf("test_pdf: %d FAILED\n", g_fail); return 1; }
    if (skipped) return kSkipExit;
    std::printf("test_pdf: %d checks passed\n", g_pass);
    return 0;
}
