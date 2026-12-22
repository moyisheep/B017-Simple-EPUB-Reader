// T5：EPUB 边界 + F5 累计闸门/大文件口径回归。
//
// F5 调和口径（任务拍板）：
//   * 保留单条目解压上限与压缩比防线（EPUBBook 内 MAX_ENTRY_SIZE）；
//   * 跨条目累计闸门 bookutil::ArchiveExtractGate 只在“条目解压”路径生效，
//     跳闸后拒绝后续条目解压，但绝不以累计总量为由拒绝 load() 打开大书；
//   * 累计闸门配合有界 LRU 缓存与按需加载（章节惰性解压）。
// 本测试：
//   1) 直接单测 ArchiveExtractGate 的累计字节/压缩比/reset 语义（F5 回归）；
//   2) 用真实 EPUB 样本验证正常开书、spine/首章可取（大文件口径：open 不设容器
//      大小上限，累计量只作用于解压取条目）；样本缺失则 SKIP。
#include "../Book/EPUBBook.h"
#include "../Book/OnDemand.h"
#include "../Book/BookSource.h"   // bookio::Source::from_memory
#include "../Platform/Platform.h" // plat::fopen_utf8 / fseek64（宽路径）
#include "../Book/Book.h"

#include <filesystem>
#include <string>
#include <cstdio>
#include <vector>
#include <cstdlib>
#include <thread>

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
} // namespace

// 整文件读入内存（等价性用例需要与文件来源共享同一份字节）。
bool read_all(const std::string& path, std::vector<std::uint8_t>& out) {
    std::FILE* f = plat::fopen_utf8(path, "rb");
    if (!f) return false;
    plat::fseek64(f, 0, SEEK_END);
    const long long n = plat::ftell64(f);
    plat::fseek64(f, 0, SEEK_SET);
    if (n <= 0) { std::fclose(f); return false; }
    out.resize(static_cast<size_t>(n));
    const size_t got = std::fread(out.data(), 1, out.size(), f);
    std::fclose(f);
    out.resize(got);
    return got == static_cast<size_t>(n);
}

int main(int argc, char** argv) {
    using bookutil::ArchiveExtractGate;

    // ---- F5：累计闸门语义 ----
    {
        // 宽松默认阈值下正常压缩比放行
        ArchiveExtractGate g;
        check(g.allow(100, 1000), "gate allows normal 10:1 entry");
        g.commit(100, 1000);
        check(g.total_out() == 1000 && g.total_in() == 100, "gate accumulates");
        check(g.allow(100, 1000), "gate allows second normal entry");

        // 累计压缩比超阈值（构造 2:1 阈值）→ 预检拒绝
        ArchiveExtractGate tight(8ull * 1024 * 1024 * 1024, 2);
        check(!tight.allow(100, 1000), "F5 cumulative ratio gate rejects amplification");
        check(!tight.tripped(), "pre-check rejection does not mutate state");

        // 累计输出字节超阈值 → 拒绝后续条目
        ArchiveExtractGate cap(100, 200);
        check(cap.allow(0, 100), "gate allows up to total cap");
        cap.commit(0, 100);
        check(!cap.allow(0, 1), "F5 cumulative byte cap rejects next extraction");
        cap.reset();
        check(cap.allow(0, 100), "gate reset re-arms (new load)");
    }

    // ---- 真实 EPUB：正常打开 + 惰性首章 ----
    const std::string td = testdata_dir(argc, argv);
    const std::string sample = find_first(td, ".epub");
    if (sample.empty()) {
        std::printf("test_epub_boundary: SKIP (no .epub under %s)\n", td.c_str());
    } else {
        std::printf("test_epub_boundary: using %s\n", sample.c_str());
        EPUBBook book;
        check(book.load(sample), "EPUB load succeeds (no container size cap)");
        check(!book.get_spine().empty(), "EPUB spine non-empty");
        if (!book.get_spine().empty()) {
            const std::string href = book.get_spine()[0].href;
            const std::string html = book.get_string(href);
            check(!html.empty(), "EPUB first spine chapter lazily extracted");
        }
        // 字数统计已移出 load 热路径：惰性计算且 UI/后台并发查询一致（共享主 Book 口径）。
        size_t w1 = 0, w2 = 0;
        std::thread t1([&] { w1 = book.get_total_words(); });
        std::thread t2([&] { w2 = book.get_total_words(); });
        t1.join();
        t2.join();
        const size_t words = book.get_total_words();
        check(w1 == w2 && words == w1, "EPUB concurrent get_total_words consistent");

        // ---- 内存来源 ≡ 文件来源：同一份字节必须解析出同一本书 ----
        // 只断言"能打开"会让内存通道退化；这里逐章比对渲染结果与字数。
        std::vector<std::uint8_t> bytes;
        if (read_all(sample, bytes) && !bytes.empty()) {
            EPUBBook memBook;
            check(memBook.load(bookio::Source::from_memory(bytes, std::filesystem::path(sample).filename().u8string())),
                  "EPUB 内存来源能打开");
            check(memBook.get_spine().size() == book.get_spine().size(),
                  "两来源：spine 数相同");
            bool same = true;
            const size_t n = std::min(memBook.get_spine().size(), book.get_spine().size());
            for (size_t i = 0; i < n && i < 3; ++i) {
                if (memBook.get_string(memBook.get_spine()[i].href) !=
                    book.get_string(book.get_spine()[i].href)) { same = false; break; }
            }
            check(same && n > 0, "两来源：前 3 章渲染 HTML 逐字节相同");
            check(memBook.get_total_words() == book.get_total_words(),
                  "两来源：正文字数相同");
        } else {
            std::printf("test_epub_boundary: FAILED to read sample bytes for memory equivalence\n");
            ++g_fail;
        }
    }

    if (g_fail) { std::printf("test_epub_boundary: %d FAILED\n", g_fail); return 1; }
    std::printf("test_epub_boundary: %d checks passed\n", g_pass);
    return 0;
}
