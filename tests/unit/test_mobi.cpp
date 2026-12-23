// T3：MOBI/AZW/AZW3 独立 CTest 链路。
// 扫描 data/ 下真实样本（.mobi/.azw/.azw3），断言可打开、spine 非空、
// 首章可取；样本缺失时打印 SKIP 并以 0 退出（CTest 视为通过，不依赖大样本入库）。
// 另对截断样本做干净失败回归（不得崩溃/抛异常）。
// G3 补充：章节级惰性解码 + 有界 LRU——load 期只建记录索引，断言 open 期 RSS
// 不随整包线性增长；翻章按需解压，多章遍历后 RSS 仍有界。
#include "../Book/MobiBook.h"
#include "../Book/Book.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <algorithm>
#include <chrono>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#include "TempDir.h"
#endif

namespace {
// ASan 树里进程工作集被 shadow 内存与 quarantine 放大（21MB 样本实测 open_delta +325MB），
// RSS 预算整体放宽；常规树仍按原阈值断言。只放宽预算，内存安全判定由 ASan 自己负责。
#ifdef SR_ASAN_BUILD
constexpr int64_t kRssBudgetScale = 8;
#else
constexpr int64_t kRssBudgetScale = 1;
#endif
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

#ifdef _WIN32
long rss_kb(bool peak) {
    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
        const SIZE_T bytes = peak ? pmc.PeakWorkingSetSize : pmc.WorkingSetSize;
        return static_cast<long>(bytes / 1024);
    }
    return -1;
}
#else
long rss_kb(bool) { return -1; }
#endif

struct Sample { std::string path; uint64_t bytes; };
std::vector<Sample> find_all(const std::string& dir, const std::vector<const char*>& exts) {
    namespace fs = std::filesystem;
    std::vector<Sample> out;
    std::error_code ec;
    if (!fs::exists(dir, ec)) return out;
    for (const auto& e : fs::directory_iterator(dir, ec)) {
        if (!e.is_regular_file()) continue;
        const std::string name = e.path().filename().string();
        for (const char* x : exts) if (ends_with_ci(name, x)) {
            const auto u8 = e.path().u8string();
            out.push_back({std::string(u8.begin(), u8.end()),
                           static_cast<uint64_t>(fs::file_size(e.path(), ec))});
            break;
        }
    }
    std::sort(out.begin(), out.end(),
              [](const Sample& a, const Sample& b) { return a.bytes > b.bytes; });
    return out;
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

// 打开单本样本并做惰性/RSS 断言；返回是否成功加载。
bool run_sample(const Sample& c, const char* tag) {
    mobi::MobiBook book;
    const long rss_base = rss_kb(false);
    const auto t0 = std::chrono::steady_clock::now();
    const bool ok = book.load(c.path);
    const auto t1 = std::chrono::steady_clock::now();
    const long rss_open = rss_kb(false);
    if (!ok) {
        std::printf("[%s] load FAILED: %s\n", tag,
                    std::filesystem::path(c.path).filename().string().c_str());
        return false;
    }
    const long open_delta = rss_open - rss_base;
    const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    const auto& spine = book.get_spine();
    std::printf("[%s] file=%.2fMB spine=%zu open_delta=%lldKB load=%.1fms\n",
                tag, c.bytes / 1048576.0, spine.size(), (long long)open_delta, ms);

    check(!spine.empty(), "MOBI spine non-empty");
    check(!book.get_title().empty(), "MOBI title parsed");

    // 翻章：首章 + 中间章 + 末章按需解压；首章必须非空。
    if (!spine.empty()) {
        const std::string first = book.get_string(spine.front().href);
        check(!first.empty(), "MOBI first chapter lazily extracted");
        const size_t mid = spine.size() / 2;
        (void)book.get_string(spine[mid].href);
        (void)book.get_string(spine.back().href);
    }
    const long rss_walk = rss_kb(false);
    const long walk_delta = rss_walk - rss_base;

    // 惰性口径：open 期不驻留整包/解压正文，open_delta 与文件大小解耦；
    // 翻章产物走有界 LRU，walk 增量不随遍历章节数线性膨胀（阈值 2× + 96MB 余量）。
    const int64_t budget_kb =
        (static_cast<int64_t>(c.bytes / 1024) * 2 + 98304) * kRssBudgetScale;
    check(open_delta < budget_kb, "MOBI open RSS not proportional to whole file");
    check(walk_delta < budget_kb * 2, "MOBI walk RSS stays bounded (LRU)");
    return true;
}
} // namespace

// CTest SKIP_RETURN_CODE（SIMP-73 F1）：缺夹具 / pdfium 未部署 = 跳过。
// 以前这里 return 0，CTest 记 passed ⇒ 没部署的树里 PDF 两条静默全绿。
constexpr int kSkipExit = 77;

int main(int argc, char** argv) {
    const std::string td = testdata_dir(argc, argv);
    const auto samples = find_all(td, {".mobi", ".azw3", ".azw"});
    if (samples.empty()) {
        std::printf("test_mobi: SKIP (no mobi/azw sample under %s)\n", td.c_str());
        return kSkipExit;   // CTest SKIP_RETURN_CODE：跳过错列，不算通过
    }

    bool any = false;
    for (size_t i = 0; i < samples.size() && i < 3; ++i) {
        std::printf("test_mobi: using %s\n", samples[i].path.c_str());
        if (run_sample(samples[i], "mobi")) any = true;
    }
    // 夹具在盘上却一本都打不开 = 真失败（旧写法只打 WARN 就返回 0，属假绿）。
    if (!any) {
        std::printf("FAIL test_mobi: %zu 个夹具在盘上但没有一本能打开\n", samples.size());
        return 1;
    }

    // 截断样本：必须干净返回 false，不得崩溃
    namespace fs = std::filesystem;
    const std::string trunc = (sr_test::temp_root("mobi") / "sr_mobi_trunc.mobi").string();
    if (copy_prefix(samples.front().path, trunc, 256)) {
        mobi::MobiBook bad;
        check(!bad.load(trunc), "truncated MOBI rejected cleanly");
    }

    if (g_fail) { std::printf("test_mobi: %d FAILED\n", g_fail); return 1; }
    std::printf("test_mobi: %d checks passed\n", g_pass);
    if (!sr_test::cleanup_temp("mobi", "test_mobi")) {
        std::printf("FAIL: temp artifacts not cleaned\n");
        ++g_fail;
    }
    return 0;
}
