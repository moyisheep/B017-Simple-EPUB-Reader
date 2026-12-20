// test_memory_bench.cpp —— 内存预算的实测取证程序（SIMP-26 验收用，非常规 ctest）
//
// 三个场景，全部实测而非估算：
//   single  ：读一本（默认取语料里最大的）的全部 spine，报 RSS 基线/峰值/结束值
//   ten     ：连读十本（每本读若干 spine 后关闭），逐本报 RSS，验证无累积泄漏
//   scroll  ：同一本来回跳读（前 10 章 → 回跳 → 前跳），报各缓存的命中/淘汰统计
//
// 用法：
//   memory_bench --scenario single --corpus <语料目录> [--limit 64]
//   memory_bench --scenario ten    --corpus <语料目录>
//   memory_bench --scenario scroll --corpus <语料目录> [--book <path>]
//
// 预算口径由环境变量控制（SR_MEM_BUDGET_MB / =0 关闭 / SR_MEM_TRACE=1）。
// 语料目录也可由 SR_CORPUS_DIR 提供；都没有 → 返回 2，ctest 记 SKIP。
#include "BookFactory.h"      // src/Book（tests_corpus.cmake 已加 include 路径）
#include "MemoryBudget.h"     // src/Platform

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#else
#include <unistd.h>
#endif

namespace {

namespace fs = std::filesystem;

// 进程驻留（Win: 工作集；Linux: RSS/HWM）。peak=true 取历史峰值。
long rss_kb(bool peak) {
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
    char line[256];
    long val = -1;
    while (std::fgets(line, sizeof(line), f)) {
        if ((peak && std::strncmp(line, "VmHWM:", 6) == 0) ||
            (!peak && std::strncmp(line, "VmRSS:", 6) == 0)) {
            if (std::sscanf(line + 6, "%ld", &val) == 1) break;
        }
    }
    std::fclose(f);
    return val;
#endif
}

long long now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool is_book_file(const fs::path& p) {
    std::string ext = p.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext == ".epub" || ext == ".txt" || ext == ".mobi" || ext == ".azw3" ||
           ext == ".azw" || ext == ".chm" || ext == ".pdf" || ext == ".djvu" ||
           ext == ".cbz" || ext == ".cbr";
}

struct BookFile {
    std::string path;
    std::uint64_t size = 0;
};

std::vector<BookFile> scan_corpus(const std::string& dir) {
    std::vector<BookFile> out;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (ec) break;
        if (!entry.is_regular_file()) continue;
        if (!is_book_file(entry.path())) continue;
        BookFile b;
        b.path = entry.path().string();
        b.size = static_cast<std::uint64_t>(entry.file_size(ec));
        if (!ec) out.push_back(std::move(b));
    }
    std::sort(out.begin(), out.end(),
              [](const BookFile& a, const BookFile& b) { return a.size > b.size; });
    return out;
}

std::string base_name(const std::string& path) {
    return fs::path(path).filename().string();
}

void print_cache_stats(const char* tag);

// 读一本书的指定 spine 区间；返回实际读出的字节数与成功章数。
struct ReadResult {
    std::size_t chapters = 0;
    std::size_t bytes = 0;
    bool opened = false;
};

ReadResult read_book(const std::string& path, std::size_t max_chapters) {
    ReadResult r;
    std::shared_ptr<Book> book = BookFactory::create(path);
    if (!book || !book->load(path)) return r;
    r.opened = true;
    const std::vector<OCFRef>& spine = book->get_spine();   // get_spine() 返回 const 引用
    const std::size_t n = std::min(spine.size(), max_chapters ? max_chapters : spine.size());
    for (std::size_t i = 0; i < n; ++i) {
        const std::string html = book->get_string(spine[i].href);
        if (!html.empty()) {
            r.bytes += html.size();
            ++r.chapters;
        }
    }
    return r;
}

// 来回跳读：前 window 章顺序读一遍，再回跳、前跳各两轮（模拟翻回去看再翻回来）。
ReadResult read_back_forth(const std::string& path, std::size_t window) {
    ReadResult r;
    std::shared_ptr<Book> book = BookFactory::create(path);
    if (!book || !book->load(path)) return r;
    r.opened = true;
    const std::vector<OCFRef>& spine = book->get_spine();   // get_spine() 返回 const 引用
    const std::size_t n = std::min(spine.size(), window);
    if (n == 0) return r;
    auto read_range = [&](std::size_t from, std::size_t to) {
        for (std::size_t i = from; i < to && i < spine.size(); ++i) {
            const std::string html = book->get_string(spine[i].href);
            if (!html.empty()) {
                r.bytes += html.size();
                ++r.chapters;
            }
        }
    };
    read_range(0, n);
    for (int round = 0; round < 2; ++round) {
        read_range(0, n);                 // 回跳到开头重读（应命中缓存）
        read_range(n / 2, n);             // 再前跳
    }
    // 必须在这里取统计：book 一旦析构，各缓存会从预算注销，统计就取不到了。
    print_cache_stats("scroll-live");
    return r;
}

void print_cache_stats(const char* tag) {
    std::vector<mem::CacheSnapshot> rows;
    mem::MemoryBudget::instance().snapshot(rows);
    for (const mem::CacheSnapshot& r : rows) {
        const unsigned long long acc = r.hits + r.misses;
        const double rate = acc ? 100.0 * double(r.hits) / double(acc) : 0.0;
        std::printf("cache,%s,%s,%zu,%zu,%zu,%llu,%llu,%llu,%.1f\n", tag,
                    r.name ? r.name : "?", r.bytes, r.cap, r.floor,
                    (unsigned long long)r.hits, (unsigned long long)r.misses,
                    (unsigned long long)r.evicts, rate);
    }
}

void print_budget_header() {
    const mem::MemoryBudget& b = mem::MemoryBudget::instance();
    std::printf("budget,enabled=%d,limit_kb=%zu\n", b.enabled() ? 1 : 0, b.limit() / 1024);
    std::printf("column,book,size,open_ms,chapters,bytes,rss_base_kb,rss_peak_kb,rss_end_kb\n");
}

int scenario_single(const std::string& corpus, const std::string& book_path) {
    std::string target = book_path;
    if (target.empty()) {
        const auto books = scan_corpus(corpus);
        if (books.empty()) return 2;
        target = books.front().path;
    }
    print_budget_header();
    const long base = rss_kb(false);
    const long long t0 = now_ms();
    const ReadResult r = read_book(target, 0);
    const long long ms = now_ms() - t0;
    const long peak = rss_kb(true);
    // 释放书籍后再取一次：证明缓存/条目随 Book 析构归还，不是留在进程里的死重
    const long after = rss_kb(false);
    std::printf("single,%s,%llu,%lld,%zu,%zu,%ld,%ld,%ld\n",
                base_name(target).c_str(),
                (unsigned long long)fs::file_size(target), ms, r.chapters, r.bytes,
                base, peak, after);
    print_cache_stats("single");
    mem::MemoryBudget::instance().dump("bench-single");
    return r.opened ? 0 : 1;
}

int scenario_ten(const std::string& corpus) {
    const auto books = scan_corpus(corpus);
    if (books.empty()) return 2;
    print_budget_header();
    const long base = rss_kb(false);
    int failures = 0;
    std::size_t done = 0;
    for (const BookFile& b : books) {
        if (done >= 10) break;
        const long before = rss_kb(false);
        const long long t0 = now_ms();
        const ReadResult r = read_book(b.path, 40);
        const long long ms = now_ms() - t0;
        if (!r.opened) { ++failures; continue; }
        ++done;
        // 每本用独立作用域：read_book 返回后 Book 已析构，内存应归还
        const long after = rss_kb(false);
        std::printf("ten,%s,%llu,%lld,%zu,%zu,%ld,%ld,%ld\n",
                    base_name(b.path).c_str(), (unsigned long long)b.size, ms,
                    r.chapters, r.bytes, before, rss_kb(true), after);
    }
    std::printf("ten_summary,books=%zu,failures=%d,rss_base_kb=%ld,rss_end_kb=%ld,delta_kb=%ld\n",
                done, failures, base, rss_kb(false), rss_kb(false) - base);
    print_cache_stats("ten");
    mem::MemoryBudget::instance().dump("bench-ten");
    return failures ? 1 : 0;
}

int scenario_scroll(const std::string& corpus, const std::string& book_path) {
    std::string target = book_path;
    if (target.empty()) {
        const auto books = scan_corpus(corpus);
        if (books.empty()) return 2;
        // 挑语料里最大的文本类书（跳读命中率对文本才有意义）
        for (const BookFile& b : books) {
            const std::string ext = fs::path(b.path).extension().string();
            if (ext == ".epub" || ext == ".txt" || ext == ".azw3" || ext == ".chm") {
                target = b.path;
                break;
            }
        }
        if (target.empty()) target = books.front().path;
    }
    print_budget_header();
    const long base = rss_kb(false);
    const long long t0 = now_ms();
    const ReadResult r = read_back_forth(target, 10);
    const long long ms = now_ms() - t0;
    std::printf("scroll,%s,%llu,%lld,%zu,%zu,%ld,%ld,%ld\n",
                base_name(target).c_str(),
                (unsigned long long)fs::file_size(target), ms, r.chapters, r.bytes,
                base, rss_kb(true), rss_kb(false));
    print_cache_stats("scroll");
    mem::MemoryBudget::instance().dump("bench-scroll");
    return r.opened ? 0 : 1;
}

void print_usage() {
    std::fprintf(stderr,
                 "usage: memory_bench --scenario <single|ten|scroll> [--corpus DIR] "
                 "[--book PATH]\n"
                 "  corpus dir may also come from env SR_CORPUS_DIR\n");
}

}  // namespace

int main(int argc, char** argv) {
    std::string scenario;
    std::string corpus;
    std::string book;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--scenario" && i + 1 < argc) scenario = argv[++i];
        else if (arg == "--corpus" && i + 1 < argc) corpus = argv[++i];
        else if (arg == "--book" && i + 1 < argc) book = argv[++i];
        else { print_usage(); return 2; }
    }
    if (corpus.empty()) {
        if (const char* env = std::getenv("SR_CORPUS_DIR"); env && *env) corpus = env;
    }
    if (scenario.empty() || (corpus.empty() && book.empty())) {
        print_usage();
        return 2;   // SKIP：没有语料目录时不判失败
    }
    while (!corpus.empty() && (corpus.back() == '/' || corpus.back() == '\\')) corpus.pop_back();

    if (scenario == "single") return scenario_single(corpus, book);
    if (scenario == "ten") return scenario_ten(corpus);
    if (scenario == "scroll") return scenario_scroll(corpus, book);
    print_usage();
    return 2;
}
