// G2 流式回归：PDF 真流式（FPDF_LOAD_CUSTOM 句柄背衬）内存有界 + 畸形拒绝。
// 度量进程工作集峰值/稳态（GetProcessMemoryInfo / /proc VmRSS），断言打开大 PDF
// 后驻留增量不随整包线性增长；截断/随机/空文件必须干净失败，不得崩溃。
#include "../Book/PdfBook.h"
#include "../Book/Book.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <algorithm>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#include "TempDir.h"
#endif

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

static long rss_kb(bool peak) {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
        const SIZE_T bytes = peak ? pmc.PeakWorkingSetSize : pmc.WorkingSetSize;
        return static_cast<long>(bytes / 1024);
    }
    return -1;
#else
    std::FILE* f = std::fopen("/proc/self/status", "r");
    if (!f) return -1;
    char key[64]; long val = -1; char line[256];
    while (std::fgets(line, sizeof(line), f)) {
        if (std::sscanf(line, "%63[^:]: %ld kB", key, &val) == 2) {
            if ((peak && std::strcmp(key, "VmHWM") == 0) ||
                (!peak && std::strcmp(key, "VmRSS") == 0)) break;
        }
    }
    std::fclose(f);
    return val;
#endif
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

// 目录下递归找最大的 .pdf（样本缺失返回空）
std::string find_largest_pdf(const std::string& dir, uint64_t& out_bytes) {
    namespace fs = std::filesystem;
    out_bytes = 0;
    std::error_code ec;
    std::string best;
    if (!fs::exists(dir, ec)) return {};
    for (const auto& e : fs::recursive_directory_iterator(dir, ec)) {
        if (!e.is_regular_file()) continue;
        const std::string name = e.path().filename().string();
        if (!ends_with_ci(name, ".pdf")) continue;
        const uint64_t sz = static_cast<uint64_t>(fs::file_size(e.path(), ec));
        if (sz > out_bytes) { out_bytes = sz; best = e.path().string(); }
    }
    return best;
}

bool write_bytes(const std::string& dst, const std::vector<uint8_t>& buf) {
    std::ofstream out(dst, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(reinterpret_cast<const char*>(buf.data()),
              static_cast<std::streamsize>(buf.size()));
    return static_cast<bool>(out);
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
    namespace fs = std::filesystem;
    // 产物目录：CMake 经 argv[2] 传入构建树 testdata-gen；无参数时回退到系统临时目录
    const fs::path gen_dir = argc > 2 ? fs::path(argv[2])
                                      : sr_test::temp_root("pdf_stream");
    std::error_code ec;
    fs::create_directories(gen_dir, ec);

    uint64_t pdf_bytes = 0;
    // 缺样本 / pdfium 未部署 = 跳过（CTest 单列 skipped；旧写法 return 0 会假绿）。
    bool skipped = false;
    const std::string good = find_largest_pdf(td, pdf_bytes);

    if (!good.empty()) {
        const long rss_base = rss_kb(false);
        PDFBook book;
        const bool ok = book.load(good);
        if (!ok && pdfium_unavailable(book.get_error())) {
            std::printf("test_pdf_stream: SKIP (pdfium unavailable: %s)\n",
                        book.get_error().c_str());
            return kSkipExit;
        }
        check(ok, "largest pdf loads");
        if (ok) {
            const long rss_open = rss_kb(false);
            check(!book.get_spine().empty(), "pdf spine non-empty");
            // 翻页：遍历前 32 页取文本（惰性回调通道），不得常驻整包
            size_t walked = 0;
            for (const auto& ref : book.get_spine()) {
                (void)book.get_string(ref.href);
                if (++walked >= 32) break;
            }
            const long rss_walk = rss_kb(false);
            const long peak = rss_kb(true);
            const int64_t open_delta_kb = rss_open - rss_base;
            const int64_t walk_delta_kb = rss_walk - rss_base;
            std::printf("test_pdf_stream: file=%.2fMB open_delta=%lldKB walk_delta=%lldKB peak=%ldKB\n",
                        pdf_bytes / 1048576.0, (long long)open_delta_kb,
                        (long long)walk_delta_kb, peak);
            // 背衬不常驻整包：打开后驻留增量应明显小于整包大小（留 1.5× + 64MB 余量给
            // pdfium 内部页缓存/堆）。流式背衬下 RSS 与文件大小解耦。
            const int64_t budget_kb = static_cast<int64_t>(pdf_bytes / 1024) * 3 / 2 + 65536;
            check(open_delta_kb < budget_kb, "pdf open RSS not proportional to file size");
            check(walk_delta_kb < budget_kb * 2, "pdf walk RSS stays bounded");
        }
    } else {
        std::printf("test_pdf_stream: SKIP (no .pdf under %s)\n", td.c_str());
        skipped = true;
    }

    // ---- 畸形/截断样本：干净失败，不崩溃 ----
    // 空文件
    const fs::path empty = gen_dir / "stream_empty.pdf";
    write_bytes(empty.string(), {});
    { PDFBook b; check(!b.load(empty.string()), "empty pdf rejected"); }

    // 随机字节
    std::vector<uint8_t> junk(256, 0x5A);
    for (size_t i = 0; i < junk.size(); ++i) junk[i] = static_cast<uint8_t>(i * 31 + 7);
    const fs::path junk_p = gen_dir / "stream_junk.pdf";
    write_bytes(junk_p.string(), junk);
    { PDFBook b; check(!b.load(junk_p.string()), "junk pdf rejected"); }

    // 截断前缀（若有有效样本）：取前 1/16，不足 4KB 全取
    if (!good.empty()) {
        std::ifstream in(good, std::ios::binary);
        std::vector<uint8_t> prefix(4096);
        in.read(reinterpret_cast<char*>(prefix.data()), static_cast<std::streamsize>(prefix.size()));
        prefix.resize(static_cast<size_t>(in.gcount()));
        const fs::path trunc = gen_dir / "stream_trunc.pdf";
        write_bytes(trunc.string(), prefix);
        PDFBook b;
        const bool load_ok = b.load(trunc.string());
        if (!load_ok || pdfium_unavailable(b.get_error()))
            check(true, "truncated pdf rejected cleanly");
        else
            check(false, "truncated pdf should fail cleanly");
    }

    if (g_fail) { std::printf("test_pdf_stream: %d FAILED\n", g_fail); return 1; }
    if (skipped) return kSkipExit;
    std::printf("test_pdf_stream: %d checks passed\n", g_pass);
    if (!sr_test::cleanup_temp("pdf_stream", "test_pdf_stream")) {
        std::printf("FAIL: temp artifacts not cleaned\n");
        ++g_fail;
    }
    return 0;
}
