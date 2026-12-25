// test_pdf_base —— pdfdoc 库 M0 基座：PDFCache（库内字节上限 LRU）与夹具生成器自检。
//
// 锁死的语义：
//   1. get 未命中不改变缓存；put/get 返回值逐字节一致；
//   2. 超过字节上限按 LRU 淘汰（最近使用保留；被淘汰的取不到）；
//   3. keep_last=true 时单条大于上限也保留最近一条；
//   4. 夹具生成器产出的 PDF 有头、有 startxref、有 %%EOF，且 startxref 指向 "xref"；
//   5. 夹具写盘文件字节数与内存一致。
#include "../../src/Book/PDFCache.h"
#include "pdf_fixture.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

namespace {

int g_fail = 0;
int g_pass = 0;

void check(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what);
        ++g_fail;
    } else {
        ++g_pass;
    }
}

// 从 PDF 文本里取 startxref 的数字（没有返回 npos）。
std::size_t find_startxref_offset(const std::string& pdf) {
    const std::string tag = "startxref\n";
    const std::size_t pos = pdf.rfind(tag);
    if (pos == std::string::npos) return std::string::npos;
    return static_cast<std::size_t>(std::strtoull(pdf.c_str() + pos + tag.size(), nullptr, 10));
}

}  // namespace

int main(int argc, char** argv) {
    const std::string scratch = (argc > 2) ? argv[2] : ".";
    std::error_code ec;
    std::filesystem::create_directories(scratch, ec);

    // ---- 1. PDFCache：基本读写 ----
    {
        pdfdoc::PDFCache<int, std::string> cache(100);
        std::string v;
        check(!cache.get(1, v), "empty cache misses");
        cache.put(1, "one", 3);
        cache.put(2, "two", 3);
        check(cache.get(1, v) && v == "one", "put/get roundtrip key 1");
        check(cache.get(2, v) && v == "two", "put/get roundtrip key 2");
        check(cache.total_bytes() == 6, "total bytes sums entries");
        check(cache.count() == 2, "count matches entries");
        cache.clear();
        check(!cache.get(1, v) && cache.count() == 0 && cache.total_bytes() == 0, "clear drops everything");
    }

    // ---- 2. PDFCache：按字节上限 LRU 淘汰 ----
    {
        pdfdoc::PDFCache<int, std::string> cache(10, false);
        cache.put(1, "aaaa", 4);
        cache.put(2, "bbbb", 4);
        cache.put(3, "cccc", 4);  // 12 > 10 ⇒ 淘汰最久未用 1
        std::string v;
        check(!cache.get(1, v), "least recently used entry is evicted");
        check(cache.get(2, v) && cache.get(3, v), "recent entries stay");
        check(cache.total_bytes() == 8, "total bytes after eviction");
    }

    // ---- 3. PDFCache：get 刷新最近使用序 ----
    {
        pdfdoc::PDFCache<int, std::string> cache(10, false);
        cache.put(1, "aaaa", 4);
        cache.put(2, "bbbb", 4);
        std::string v;
        check(cache.get(1, v), "touch 1");
        cache.put(3, "cccc", 4);  // 应淘汰 2（1 刚被 get 过）
        check(cache.get(1, v), "touched entry survives");
        check(!cache.get(2, v), "untouched entry is evicted");
    }

    // ---- 4. PDFCache：keep_last=true 单条超上限仍保留 ----
    {
        pdfdoc::PDFCache<int, std::string> cache(4, true);
        cache.put(7, "0123456789", 10);
        std::string v;
        check(cache.get(7, v) && v == "0123456789", "keep_last keeps a single oversized entry");
        cache.put(8, "0123456789", 10);  // 两条 10B：总 20 > 4，必须淘汰 7
        check(!cache.get(7, v), "keep_last still evicts when more than one entry exists");
    }

    // ---- 5. 夹具生成器：最小 PDF 的结构 ----
    {
        const std::string pdf = pdf_fixture::minimal_one_page_pdf();
        check(pdf.rfind("%PDF-1.7", 0) == 0, "fixture starts with %PDF-1.7");
        check(pdf.find("%%EOF") != std::string::npos, "fixture ends with %%EOF");
        const std::size_t off = find_startxref_offset(pdf);
        check(off != std::string::npos && off < pdf.size(), "startxref offset is in range");
        check(off != std::string::npos && pdf.compare(off, 4, "xref") == 0, "startxref points at xref");
        check(pdf.find("1 0 obj") != std::string::npos, "fixture has object 1");
        check(pdf.find("/Type /Catalog") != std::string::npos, "fixture has a Catalog");
        check(pdf.find("/Type /Page") != std::string::npos, "fixture has a Page");
        check(pdf.find("Hello, PDF!") != std::string::npos, "fixture content stream carries text");
    }

    // ---- 6. 夹具写盘：字节数一致 ----
    {
        const std::string pdf = pdf_fixture::minimal_one_page_pdf();
        const std::string path = scratch + "/pdf_base_fixture.pdf";
        check(pdf_fixture::Writer::write_file(path, pdf), "fixture written to scratch");
        std::FILE* f = std::fopen(path.c_str(), "rb");
        if (f) {
            std::fseek(f, 0, SEEK_END);
            const long n = std::ftell(f);
            std::fclose(f);
            check(n == static_cast<long>(pdf.size()), "written fixture size matches");
        } else {
            check(false, "fixture reopened");
        }
    }

    std::printf("test_pdf_base: pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
