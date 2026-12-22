// G13 解析器畸形声明 / 资源放大 fuzz（确定性回归，无 libFuzzer 依赖）。
//
// 避开既有 test_parser_fuzz / test_parser_security / test_container_stream 已覆盖类别
// （空文件、单字节、魔数截断、种子翻转/截断/插入、全 0xFF/0xAA、256B 随机、4KB 前缀截断、
//  text_util 随机流、rarx 随机参数），本目标聚焦：
//   1. 声明溢出：ZIP 中央目录条目解压/压缩尺寸域伪造超单条目上限；MOBI 记录数溢出；
//      CHM 目录尺寸域越界；
//   2. 压缩比炸弹：极小压缩输入声明巨大输出（超 200:1 累计闸门）；
//   3. 长度域不符：中央目录尺寸与实际载荷不一致；
//   4. OPF 悬空引用：spine idref / manifest href 指向不存在条目；
//   5. PDF 伪造 xref / 对象偏移。
// 契约：BookFactory::create + load 干净返回 false 或安全加载；后续查询不抛异常、不崩溃；
// 被闸门拒绝的条目取回为空。
#include "../Book/BookFactory.h"
#include "../Book/BookSource.h"
#include "../Book/Book.h"
#include "../Book/PdfBook.h"
#include "../Book/MobiBook.h"
#include "../Book/CHMBook.h"
#include "../Book/CbzBook.h"
#include "../Book/EPUBBook.h"
#include <miniz/miniz.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <algorithm>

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
    return (fs::path(td) / ".." / "app" / "build-t" / "fuzz-gen").string();
}

bool write_bytes(const std::string& path, const std::vector<uint8_t>& buf) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    if (!buf.empty())
        f.write(reinterpret_cast<const char*>(buf.data()),
                static_cast<std::streamsize>(buf.size()));
    return static_cast<bool>(f);
}

uint16_t rd16(const uint8_t* p) { return uint16_t(p[0]) | (uint16_t(p[1]) << 8); }
uint32_t rd32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) |
           (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
void wr32(uint8_t* p, uint32_t v) {
    p[0] = uint8_t(v); p[1] = uint8_t(v >> 8);
    p[2] = uint8_t(v >> 16); p[3] = uint8_t(v >> 24);
}
void wrBE16(uint8_t* p, uint16_t v) { p[0] = uint8_t(v >> 8); p[1] = uint8_t(v); }
void wrLE64(uint8_t* p, uint64_t v) {
    for (int i = 0; i < 8; ++i) p[i] = uint8_t(v >> (8 * i));
}

// 经工厂走完整开书入口；任何异常都视为 harness 失败。
// 加载成功也安全查询基础接口与首个 spine 条目；返回 false 表示逃逸异常。
bool exercise_path(const std::string& path) {
    try {
        auto book = BookFactory::create(path);
        if (book) {
            const bool ok = book->load(path);
            if (ok) {
                (void)book->get_title();
                (void)book->get_version();
                (void)book->get_spine();
                (void)book->get_ocf_package();
                if (!book->get_spine().empty())
                    (void)book->get_string(book->get_spine()[0].href);
                (void)book->get_binary("", "probe.bin");
            }
        }
        return true;
    } catch (...) {
        return false;
    }
}

// ---- miniz 合成合法 ZIP ----
struct ZipEntry { std::string name; std::vector<uint8_t> data; };

// 内存 ZIP：直接在堆上合成容器字节，不落盘（模糊用例不应每条超生一个文件）。
std::vector<uint8_t> build_zip_mem(const std::vector<ZipEntry>& entries, bool* ok) {
    std::vector<uint8_t> out;
    mz_zip_archive z{};
    if (!mz_zip_writer_init_heap(&z, 0, 0)) { if (ok) *ok = false; return out; }
    bool good = true;
    for (const auto& e : entries) {
        if (!mz_zip_writer_add_mem(&z, e.name.c_str(), e.data.data(), e.data.size(),
                                   static_cast<mz_uint>(MZ_DEFAULT_COMPRESSION)))
            good = false;
    }
    void* buf = nullptr;
    size_t sz = 0;
    if (good && mz_zip_writer_finalize_heap_archive(&z, &buf, &sz) && buf && sz > 0) {
        out.assign(static_cast<uint8_t*>(buf), static_cast<uint8_t*>(buf) + sz);
        mz_free(buf);
    } else {
        good = false;
    }
    mz_zip_writer_end(&z);
    if (ok) *ok = good && !out.empty();
    return out;
}

// 中央目录尺寸域伪造；在内存字节上改最后一个条目。
bool patch_last_entry_sizes_mem(std::vector<uint8_t>& buf, uint32_t comp, uint32_t uncomp) {
    long eocd = -1;
    for (long i = static_cast<long>(buf.size()) - 22; i >= 0; --i) {
        if (rd32(buf.data() + i) == 0x06054b50u) { eocd = i; break; }
    }
    if (eocd < 0) return false;
    const uint32_t cd_off = rd32(buf.data() + eocd + 16);
    const uint32_t cd_size = rd32(buf.data() + eocd + 12);
    if (cd_off == 0 || cd_off + cd_size > buf.size()) return false;
    uint32_t p = cd_off, last = 0;
    while (p + 46 <= cd_off + cd_size) {
        if (rd32(buf.data() + p) != 0x02014b50u) break;
        last = p;
        const uint16_t nl = rd16(buf.data() + p + 28);
        const uint16_t el = rd16(buf.data() + p + 30);
        const uint16_t cl = rd16(buf.data() + p + 32);
        p += 46 + nl + el + cl;
    }
    if (last == 0) return false;
    wr32(buf.data() + last + 20, comp);
    wr32(buf.data() + last + 24, uncomp);
    return true;
}

// 内存来源走完整开书入口；name_hint 仅供格式嗅探。
bool exercise_mem(const std::string& name_hint, const std::vector<uint8_t>& bytes) {
    try {
        auto book = BookFactory::create_memory(name_hint, bytes.data(), bytes.size());
        if (book) {
            const bool ok = book->load(bookio::Source::from_memory(bytes, name_hint));
            if (ok) {
                (void)book->get_title();
                (void)book->get_version();
                (void)book->get_spine();
                (void)book->get_ocf_package();
                if (!book->get_spine().empty())
                    (void)book->get_string(book->get_spine()[0].href);
                (void)book->get_binary("", "probe.bin");
            }
        }
        return true;
    } catch (...) {
        return false;
    }
}

bool safe_load_mem(Book& book, const std::vector<uint8_t>& bytes,
                   const std::string& name_hint, const char* what) {
    try { return book.load(bookio::Source::from_memory(bytes, name_hint)); }
    catch (...) { check(false, what); return false; }
}

const std::string kContainer =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
    "<container version=\"1.0\" xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">"
    "<rootfiles><rootfile full-path=\"OEBPS/content.opf\" "
    "media-type=\"application/oebps-package+xml\"/></rootfiles></container>";

std::string epub_opf(const std::string& spine_idref) {
    return
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<package xmlns=\"http://www.idpf.org/2007/opf\" version=\"3.0\" "
        "unique-identifier=\"uid\">"
        "<metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\">"
        "<dc:identifier id=\"uid\">urn:uuid:fuzz</dc:identifier>"
        "<dc:title>Fuzz</dc:title></metadata>"
        "<manifest><item id=\"ch1\" href=\"ch1.xhtml\" "
        "media-type=\"application/xhtml+xml\"/></manifest>"
        "<spine><itemref idref=\"" + spine_idref + "\"/></spine></package>";
}

// 直接持有 Book 实例的加载路径同样纳入异常护栏：逃逸异常记 FAIL 而非崩进程。
bool safe_load(Book& book, const std::string& path, const char* what) {
    try { return book.load(path); }
    catch (...) { check(false, what); return false; }
}

bool pdfium_unavailable(const std::string& err) {
    return err.find("DLL") != std::string::npos ||
           err.find("导出函数") != std::string::npos;
}
} // namespace

int main(int argc, char** argv) {
    const std::string td = testdata_dir(argc, argv);
    const fs::path gdir(gen_dir(argc, argv, td));
    std::error_code ec;
    fs::create_directories(gdir, ec);

    const std::string small_xhtml =
        "<?xml version=\"1.0\"?><html xmlns=\"http://www.w3.org/1999/xhtml\">"
        "<body><p>hello</p></body></html>";
    const std::vector<uint8_t> xhtml_bytes(small_xhtml.begin(), small_xhtml.end());

    // ---- 1. ZIP 声明溢出：解压尺寸 > 单条目上限（EPUB 128MB / CBZ 256MB） ----
    // 1a. EPUB：伪造章条目声明 512MB，实际 1KB；闸门/预检必须在分配大块前拒绝。
    {
        const std::string hint = "fuzz_zip_overflow.epub";
        const std::string opf1 = epub_opf("ch1");
        const std::vector<ZipEntry> entries = {
            {"mimetype", {'a','p','p','l','i','c','a','t','i','o','n','/','e','p','u','b','+','z','i','p'}},
            {"META-INF/container.xml", std::vector<uint8_t>(kContainer.begin(), kContainer.end())},
            {"OEBPS/content.opf", std::vector<uint8_t>(opf1.begin(), opf1.end())},
            {"OEBPS/ch1.xhtml", xhtml_bytes},
        };
        bool zb = false;
        std::vector<uint8_t> zbytes = build_zip_mem(entries, &zb);
        check(zb, "overflow epub built in memory");
        check(patch_last_entry_sizes_mem(zbytes, 1024, 0x20000000u), "overflow sizes patched");
        check(exercise_mem(hint, zbytes), "overflow epub no exception");
        std::printf("[sec1a] overflow epub probed\n");
        EPUBBook book;
        if (safe_load_mem(book, zbytes, hint, "overflow epub load threw")) {
            const std::string s = book.get_string("OEBPS/ch1.xhtml");
            check(s.empty(), "overflow epub entry rejected by gate");
        }
    }
    // 1b. CBZ：伪造页条目声明 512MB，实际 1KB。
    {
        const std::string hint = "fuzz_zip_overflow.cbz";
        const std::vector<uint8_t> png(1024, 0x55);
        const std::vector<ZipEntry> entries = {{"page_0001.png", png}};
        bool zb = false;
        std::vector<uint8_t> zbytes = build_zip_mem(entries, &zb);
        check(zb, "overflow cbz built in memory");
        check(patch_last_entry_sizes_mem(zbytes, 1024, 0x20000000u), "overflow cbz sizes patched");
        check(exercise_mem(hint, zbytes), "overflow cbz no exception");
        std::printf("[sec1b] overflow cbz probed\n");
        CBZBook book;
        if (safe_load_mem(book, zbytes, hint, "overflow cbz load threw")) {
            const auto b = book.get_binary("", "#img=1");
            check(b.empty(), "overflow cbz page rejected by gate");
        }
    }

    // ---- 2. 压缩比炸弹：解压 64MB / 压缩 1KB（65536:1 > 200:1 累计闸门） ----
    {
        const std::string hint = "fuzz_ratio_bomb.epub";
        const std::string opf2 = epub_opf("ch1");
        const std::vector<ZipEntry> entries = {
            {"mimetype", {'a','p','p','l','i','c','a','t','i','o','n','/','e','p','u','b','+','z','i','p'}},
            {"META-INF/container.xml", std::vector<uint8_t>(kContainer.begin(), kContainer.end())},
            {"OEBPS/content.opf", std::vector<uint8_t>(opf2.begin(), opf2.end())},
            {"OEBPS/ch1.xhtml", xhtml_bytes},
        };
        bool zb = false;
        std::vector<uint8_t> zbytes = build_zip_mem(entries, &zb);
        check(zb, "bomb epub built in memory");
        check(patch_last_entry_sizes_mem(zbytes, 1024, 64u * 1024u * 1024u), "bomb sizes patched");
        check(exercise_mem(hint, zbytes), "ratio bomb epub no exception");
        std::printf("[sec2] ratio bomb probed\n");
        EPUBBook book;
        if (safe_load_mem(book, zbytes, hint, "bomb epub load threw")) {
            const std::string s = book.get_string("OEBPS/ch1.xhtml");
            check(s.empty(), "ratio bomb epub entry rejected by gate");
        }
    }

    // ---- 3. 长度域与实际不符：声明 8MB，实际 1KB（未超单条目上限） ----
    {
        const std::string hint = "fuzz_len_mismatch.epub";
        const std::string opf3 = epub_opf("ch1");
        const std::vector<ZipEntry> entries = {
            {"mimetype", {'a','p','p','l','i','c','a','t','i','o','n','/','e','p','u','b','+','z','i','p'}},
            {"META-INF/container.xml", std::vector<uint8_t>(kContainer.begin(), kContainer.end())},
            {"OEBPS/content.opf", std::vector<uint8_t>(opf3.begin(), opf3.end())},
            {"OEBPS/ch1.xhtml", xhtml_bytes},
        };
        bool zb = false;
        std::vector<uint8_t> zbytes = build_zip_mem(entries, &zb);
        check(zb, "mismatch epub built in memory");
        check(patch_last_entry_sizes_mem(zbytes, 1024, 8u * 1024u * 1024u), "mismatch sizes patched");
        check(exercise_mem(hint, zbytes), "length mismatch epub no exception");
        std::printf("[sec3] length mismatch probed\n");
    }

    // ---- 4. OPF 悬空引用：spine idref 不在 manifest ----
    {
        const std::string hint = "fuzz_dangling.epub";
        const std::string opf4 = epub_opf("ghost");
        const std::vector<ZipEntry> entries = {
            {"mimetype", {'a','p','p','l','i','c','a','t','i','o','n','/','e','p','u','b','+','z','i','p'}},
            {"META-INF/container.xml", std::vector<uint8_t>(kContainer.begin(), kContainer.end())},
            {"OEBPS/content.opf", std::vector<uint8_t>(opf4.begin(), opf4.end())},
            {"OEBPS/ch1.xhtml", xhtml_bytes},
        };
        bool zb = false;
        std::vector<uint8_t> zbytes = build_zip_mem(entries, &zb);
        check(zb, "dangling epub built in memory");
        check(exercise_mem(hint, zbytes), "dangling opf no exception");
        std::printf("[sec4] dangling opf probed\n");
    }

    // ---- 5. MOBI 记录数溢出：PDB 头 num_records=0xFFFF，小文件 ----
    {
        std::vector<uint8_t> mobi(110, 0);
        std::memcpy(&mobi[60], "BOOK", 4);
        std::memcpy(&mobi[64], "MOBI", 4);
        wrBE16(&mobi[76], 0xFFFFu);
        const fs::path p = gdir / "fuzz_mobi_records.mobi";
        check(write_bytes(p.string(), mobi), "mobi overflow written");
        check(exercise_path(p.string()), "mobi record overflow no exception");
        std::printf("[sec5] mobi overflow probed\n");
        mobi::MobiBook book;
        check(!safe_load(book, p.string(), "mobi overflow load threw"),
              "mobi record-count overflow rejected");
    }

    // ---- 6. CHM 目录尺寸域越界：dir_len 声明超出文件 ----
    {
        std::vector<uint8_t> chm(0x60, 0);
        std::memcpy(chm.data(), "ITSF", 4);
        wr32(&chm[4], 2);             // version 2
        wr32(&chm[8], 0x58);          // header len
        wrLE64(&chm[0x48], 0x100);    // dir_off
        wrLE64(&chm[0x50], 0x7FFFFFFFFFFFFFFFull);  // dir_len 越界
        const fs::path p = gdir / "fuzz_chm_dirlen.chm";
        check(write_bytes(p.string(), chm), "chm overflow written");
        check(exercise_path(p.string()), "chm dirlen overflow no exception");
        std::printf("[sec6] chm overflow probed\n");
        CHMBook book;
        check(!safe_load(book, p.string(), "chm overflow load threw"),
              "chm dirlen overflow rejected");
    }

    // ---- 7. PDF 伪造 xref / 对象偏移（pdfium 缺失则 SKIP） ----
    {
        std::string pdf = "%PDF-1.4\n";
        pdf += std::string(4096, '\0');
        pdf += "xref\n1 1\n9999999999 00000 n \ntrailer<< /Size 1 /Root 1 0 R >>\n%%EOF\n";
        const fs::path p = gdir / "fuzz_pdf_xref.pdf";
        check(write_bytes(p.string(), std::vector<uint8_t>(pdf.begin(), pdf.end())),
              "pdf forged written");
        PDFBook book;
        const bool ok = safe_load(book, p.string(), "forged pdf load threw");
        std::printf("[sec7] forged pdf probed\n");
        if (!ok && pdfium_unavailable(book.get_error())) {
            std::printf("[fuzz-pdf] SKIP (pdfium unavailable: %s)\n",
                        book.get_error().c_str());
        } else {
            check(exercise_path(p.string()), "forged pdf no exception");
            check(!ok, "forged pdf rejected cleanly");
        }
    }

    if (g_fail) { std::printf("test_fuzz_parsers: %d FAILED\n", g_fail); return 1; }
    std::printf("test_fuzz_parsers: %d checks passed\n", g_pass);
    return 0;
}
