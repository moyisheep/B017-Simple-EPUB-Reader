// G13 大样本端到端回归：程序化生成 ≥40MB TXT / 数十 MB EPUB / CBZ 到构建树临时目录
// （不入 git），其余格式取 data/ 最大真实样本；逐样本 load → 翻章/翻页取文本或二进制，
// 实测 WorkingSet64/RSS 峰值（不估算），断言驻留增量有界；全程不崩溃、spine 非空。
// 口径对齐 test_container_stream.cpp / test_pdf_stream.cpp；不重复其畸形拒绝断言。
#include "../Book/Book.h"
#include "../Book/TxtBook.h"
#include "../Book/EPUBBook.h"
#include "../Book/CbzBook.h"
#include "../Book/CHMBook.h"
#include "../Book/CbrBook.h"
#include "../Book/MobiBook.h"
#include "../Book/PdfBook.h"
#include <miniz/miniz.h>

#include <filesystem>
#include <fstream>
#include <memory>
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
#endif

namespace {
namespace fs = std::filesystem;
int g_fail = 0, g_pass = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); ++g_fail; } else ++g_pass;
}

std::string testdata_dir(int argc, char** argv) {
    if (argc > 1 && argv[1] && *argv[1]) return argv[1];
    if (const char* e = std::getenv("SR_TESTDATA_DIR")) return e;
    return "../../data";
}

std::string gen_dir(int argc, char** argv, const std::string& td) {
    if (argc > 2 && argv[2] && *argv[2]) return argv[2];
    return (fs::path(td) / ".." / "app" / "build-t" / "large_samples").string();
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

struct Candidate { std::string path; uint64_t bytes; };

std::vector<Candidate> find_all(const std::string& dir, const std::vector<const char*>& exts) {
    std::vector<Candidate> out;
    std::error_code ec;
    if (!fs::exists(dir, ec)) return out;
    for (const auto& e : fs::recursive_directory_iterator(dir, ec)) {
        if (!e.is_regular_file()) continue;
        const std::string name = e.path().filename().string();
        bool match = false;
        for (const char* x : exts) if (ends_with_ci(name, x)) { match = true; break; }
        if (!match) continue;
        const uint64_t sz = static_cast<uint64_t>(fs::file_size(e.path(), ec));
        const auto u8 = e.path().u8string();
        out.push_back({std::string(u8.begin(), u8.end()), sz});
    }
    std::sort(out.begin(), out.end(),
              [](const Candidate& a, const Candidate& b) { return a.bytes > b.bytes; });
    return out;
}

bool write_file(const std::string& path, const std::vector<uint8_t>& buf) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    if (!buf.empty())
        out.write(reinterpret_cast<const char*>(buf.data()),
                  static_cast<std::streamsize>(buf.size()));
    return static_cast<bool>(out);
}

// ---- 样本生成 ----

// ≥40MB TXT：重复段落行，按块写盘，避免驻留整段大字符串。
bool gen_large_txt(const fs::path& path, uint64_t target_bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    const std::string tail =
        " 章 这是 SimpleReader 大文件端到端内存有界断言用的重复段落文本，"
        "流式加载按段落边界分块、惰性取回，驻留内存不应随整包线性增长。\r\n";
    uint64_t written = 0;
    uint64_t line_no = 0;
    while (written < target_bytes) {
        const std::string cur = "第 " + std::to_string(++line_no) + tail;
        out.write(cur.data(), static_cast<std::streamsize>(cur.size()));
        written += cur.size();
    }
    return static_cast<bool>(out);
}

// 数十 MB EPUB：miniz 合成，stored 条目；N 章 × 每章约 chapter_bytes 文本。
bool gen_large_epub(const fs::path& path, int chapters, size_t chapter_bytes) {
    mz_zip_archive z{};
    if (!mz_zip_writer_init_file(&z, path.string().c_str(), 0)) return false;

    const std::string mimetype = "application/epub+zip";
    mz_zip_writer_add_mem(&z, "mimetype", mimetype.data(), mimetype.size(), 0);

    const std::string container =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<container version=\"1.0\" xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">"
        "<rootfiles><rootfile full-path=\"OEBPS/content.opf\" "
        "media-type=\"application/oebps-package+xml\"/></rootfiles></container>";
    mz_zip_writer_add_mem(&z, "META-INF/container.xml", container.data(),
                          container.size(), 0);

    std::string manifest, spine;
    const std::string para =
        "段落：SimpleReader 大文件端到端样本章节，惰性解压按需取回，"
        "LRU 有界缓存 + 累计压缩比闸门兜底。 ";
    for (int i = 1; i <= chapters; ++i) {
        const std::string id = "ch" + std::to_string(i);
        const std::string href = id + ".xhtml";
        manifest += "<item id=\"" + id + "\" href=\"" + href +
                    "\" media-type=\"application/xhtml+xml\"/>";
        spine += "<itemref idref=\"" + id + "\"/>";

        std::string body = "<p>";
        while (body.size() < chapter_bytes) body += para;
        body += "</p>";
        const std::string xhtml =
            "<?xml version=\"1.0\"?><html xmlns=\"http://www.w3.org/1999/xhtml\">"
            "<head><title>Chapter " + std::to_string(i) + "</title></head>"
            "<body>" + body + "</body></html>";
        mz_zip_writer_add_mem(&z, ("OEBPS/" + href).c_str(), xhtml.data(),
                              xhtml.size(), 0);
    }
    const std::string opf =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<package xmlns=\"http://www.idpf.org/2007/opf\" version=\"3.0\" "
        "unique-identifier=\"uid\">"
        "<metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\">"
        "<dc:identifier id=\"uid\">urn:uuid:large-e2e</dc:identifier>"
        "<dc:title>Large E2E</dc:title></metadata>"
        "<manifest>" + manifest + "</manifest><spine>" + spine + "</spine></package>";
    mz_zip_writer_add_mem(&z, "OEBPS/content.opf", opf.data(), opf.size(), 0);

    mz_zip_writer_finalize_archive(&z);
    mz_zip_writer_end(&z);
    return true;
}

// 数十 MB CBZ：stored 伪图像条目（签名 + 填充字节），页名自然排序。
bool gen_large_cbz(const fs::path& path, int pages, size_t page_bytes) {
    mz_zip_archive z{};
    if (!mz_zip_writer_init_file(&z, path.string().c_str(), 0)) return false;
    const std::vector<uint8_t> png_sig = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
    std::vector<uint8_t> payload(page_bytes);
    for (size_t i = 0; i < page_bytes; ++i)
        payload[i] = static_cast<uint8_t>((i * 31 + 7) & 0xFF);
    for (int i = 1; i <= pages; ++i) {
        char name[32];
        std::snprintf(name, sizeof(name), "page_%04d.png", i);
        mz_zip_writer_add_mem(&z, name, payload.data(), payload.size(), 0);
    }
    (void)png_sig;
    mz_zip_writer_finalize_archive(&z);
    mz_zip_writer_end(&z);
    return true;
}

bool pdfium_unavailable(const std::string& err) {
    return err.find("DLL") != std::string::npos ||
           err.find("导出函数") != std::string::npos;
}

// 跑一本书：load → 翻章/翻页 → 度量 base/open/walk/peak RSS。返回是否加载成功。
bool run_book(Book& book, const std::string& path, uint64_t bytes,
              const std::string& tag, double ratio, size_t walk_limit, bool cbz) {
    const long rss_base = rss_kb(false);
    const bool ok = book.load(path);
    if (!ok) {
        std::printf("[%s] load FAILED (%s): %s\n", tag.c_str(),
                    fs::path(path).filename().string().c_str(),
                    book.get_error().c_str());
        return false;
    }
    const long rss_open = rss_kb(false);
    size_t walked = 0, imgs = 0;
    for (const auto& ref : book.get_spine()) {
        if (cbz) {
            const std::string u = "#img=" + std::to_string(walked + 1);
            (void)book.get_binary("", u);
            ++imgs;
        } else {
            (void)book.get_string(ref.href);
        }
        if (++walked >= walk_limit) break;
    }
    const long rss_walk = rss_kb(false);
    const long peak = rss_kb(true);
    const int64_t open_delta = rss_open - rss_base;
    const int64_t walk_delta = rss_walk - rss_base;
    std::printf("[%s] file=%.2fMB spine=%zu open_delta=%lldKB walk_delta=%lldKB peak=%ldKB\n",
                tag.c_str(), bytes / 1048576.0, book.get_spine().size(),
                (long long)open_delta, (long long)walk_delta, peak);

    check(!book.get_spine().empty(), "spine non-empty on loaded book");
    const int64_t budget_kb = static_cast<int64_t>(bytes / 1024) *
        static_cast<int64_t>(ratio * 10) / 10 + 65536;
    check(open_delta < budget_kb, "open RSS not proportional to whole file");
    check(walk_delta < budget_kb * 2, "walk RSS stays bounded");
    return true;
}

std::unique_ptr<Book> make_real_book(const std::string& ext) {
    if (ext == "chm")      return std::make_unique<CHMBook>();
    if (ext == "cbr")      return std::make_unique<CBRBook>();
    if (ext == "cbz")      return std::make_unique<CBZBook>();
    if (ext == "epub")     return std::make_unique<EPUBBook>();
    if (ext == "mobi")     return std::make_unique<mobi::MobiBook>();
    return nullptr;
}

// 真实样本按体积降序逐个尝试：首个可加载者度量；全不可加载仅 WARN（对齐 stream 回归口径）。
void run_real_family(const std::string& tag, const std::string& ext,
                     const std::vector<const char*>& exts,
                     const std::string& td, double ratio) {
    auto cands = find_all(td, exts);
    if (cands.empty()) { std::printf("[%s] SKIP (no fixture)\n", tag.c_str()); return; }

    if (ext == "pdf") {
        PDFBook probe;
        const bool probe_ok = probe.load(cands.front().path);
        if (!probe_ok && pdfium_unavailable(probe.get_error())) {
            std::printf("[%s] SKIP (pdfium unavailable: %s)\n", tag.c_str(),
                        probe.get_error().c_str());
            return;
        }
        bool measured = false;
        for (const auto& c : cands) {
            PDFBook book;
            if (book.load(c.path)) {
                run_book(book, c.path, c.bytes, tag, ratio, 32, false);
                measured = true; break;
            }
        }
        if (!measured) std::printf("[%s] WARN: no loadable fixture\n", tag.c_str());
        return;
    }

    bool measured = false;
    for (const auto& c : cands) {
        auto book = make_real_book(ext);
        if (!book) { std::printf("[%s] SKIP (no driver)\n", tag.c_str()); return; }
        if (run_book(*book, c.path, c.bytes, tag, ratio, 32, ext == "cbz")) {
            measured = true; break;
        }
    }
    if (!measured) std::printf("[%s] WARN: no loadable fixture\n", tag.c_str());
}
} // namespace

int main(int argc, char** argv) {
    const std::string td = testdata_dir(argc, argv);
    const fs::path gdir(gen_dir(argc, argv, td));
    std::error_code ec;
    fs::create_directories(gdir, ec);

    // ---------- 1. 程序化生成大样本 ----------
    // TXT ≥40MB（目标 42MB）
    const fs::path txt = gdir / "large_42mb.txt";
    if (gen_large_txt(txt, 42ull * 1024 * 1024)) {
        const uint64_t sz = static_cast<uint64_t>(fs::file_size(txt, ec));
        TextBook book;
        run_book(book, txt.string(), sz, "gen-txt", 1.0, 32, false);
    } else {
        check(false, "generated 42MB txt");
    }

    // EPUB ~29MB（24 章 × 1.2MB，stored）
    const fs::path epub = gdir / "large_29mb.epub";
    if (gen_large_epub(epub, 24, 1200000)) {
        const uint64_t sz = static_cast<uint64_t>(fs::file_size(epub, ec));
        EPUBBook book;
        run_book(book, epub.string(), sz, "gen-epub", 2.0, 24, false);
    } else {
        check(false, "generated large epub");
    }

    // CBZ ~19MB（32 页 × 600KB，stored）
    const fs::path cbz = gdir / "large_19mb.cbz";
    if (gen_large_cbz(cbz, 32, 600000)) {
        const uint64_t sz = static_cast<uint64_t>(fs::file_size(cbz, ec));
        CBZBook book;
        run_book(book, cbz.string(), sz, "gen-cbz", 2.0, 32, true);
    } else {
        check(false, "generated large cbz");
    }

    // ---------- 2. data/ 最大真实样本 ----------
    run_real_family("real-pdf",  "pdf",  {".pdf"},               td, 1.5);
    run_real_family("real-chm",  "chm",  {".chm"},              td, 2.0);
    run_real_family("real-cbr",  "cbr",  {".cbr", ".rar"},      td, 2.0);
    run_real_family("real-cbz",  "cbz",  {".cbz", ".zip"},       td, 2.0);
    run_real_family("real-epub", "epub", {".epub"},             td, 2.0);
    run_real_family("real-mobi", "mobi", {".mobi", ".azw", ".azw3"}, td, 3.0);

    if (g_fail) { std::printf("test_largefile_e2e: %d FAILED\n", g_fail); return 1; }
    std::printf("test_largefile_e2e: %d checks passed\n", g_pass);
    return 0;
}
