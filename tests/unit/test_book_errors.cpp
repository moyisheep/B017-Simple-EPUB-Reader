// B6：加载错误分类（LoadErrorKind）回归——损坏 / 缺失 / DRM 三类样本必须
// 落在对应类别且 get_error 非空（错误页文案分派与诊断依赖该契约）。
#include "../Book/Book.h"
#include "../Book/EPUBBook.h"
#include "../Book/MobiBook.h"
#include "../Book/CHMBook.h"
#include "../Book/DjvuBook.h"
#include "../Book/PdfBook.h"
#include "../Book/CbzBook.h"
#include "../Book/CbrBook.h"
#include "../Book/TxtBook.h"
#include "../Book/HtmlBook.h"
#include "../Book/MarkdownBook.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include "TempDir.h"

namespace fs = std::filesystem;
namespace {
int g_fail = 0, g_pass = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); ++g_fail; } else ++g_pass;
}

// 重载：调用点常传临时 std::string（如 "stable code " + c.code），
// 让 check 自己持有引用，比要求每个调用点写 .c_str() 更安全。
void check(bool ok, const std::string& what) { check(ok, what.c_str()); }

std::string testdata_dir(int argc, char** argv) {
    if (argc > 1 && argv[1] && *argv[1]) return argv[1];
    if (const char* e = std::getenv("SR_TESTDATA_DIR")) return e;
    return "../../data";
}

bool ends_with_ci(const std::string& s, const char* suf) {
    size_t n = std::strlen(suf);
    if (s.size() < n) return false;
    for (size_t i = 0; i < n; ++i) {
        char a = s[s.size() - n + i], b = suf[i];
        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

// 最小样本侦察：返回指定扩展名中体积最小者（DRM 补丁测试用，控制耗时）。
std::string find_smallest(const std::string& dir, std::vector<const char*> exts) {
    std::string best;
    uint64_t best_sz = UINT64_MAX;
    std::error_code ec;
    if (!fs::exists(dir, ec)) return best;
    for (const auto& e : fs::recursive_directory_iterator(dir, ec)) {
        if (!e.is_regular_file()) continue;
        const std::string name = e.path().filename().string();
        bool match = false;
        for (const char* x : exts) if (ends_with_ci(name, x)) { match = true; break; }
        if (!match) continue;
        const uint64_t sz = static_cast<uint64_t>(fs::file_size(e.path(), ec));
        if (sz < best_sz) {
            best_sz = sz;
            const auto u8 = e.path().u8string();
            best.assign(u8.begin(), u8.end());
        }
    }
    return best;
}

bool write_zeros(const fs::path& p, size_t n) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    const std::vector<char> z(n, 0);
    out.write(z.data(), static_cast<std::streamsize>(z.size()));
    return static_cast<bool>(out);
}

uint32_t be32(const unsigned char* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) |
           (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

} // namespace

int main(int argc, char** argv) {
    const std::string td = testdata_dir(argc, argv);
    const fs::path gen = argc > 2 ? fs::path(argv[2])
                                  : sr_test::temp_root("book_errors");
    std::error_code ec;
    fs::create_directories(gen, ec);

    // 1) 损坏容器：全零文件必须干净失败 → Corrupt，且带可展示的错误信息。
    struct JunkCase { const char* ext; const char* name; };
    const JunkCase junk[] = {
        {"epub", "err_junk.epub"}, {"mobi", "err_junk.mobi"},
        {"chm", "err_junk.chm"},   {"djvu", "err_junk.djvu"},
        {"cbz", "err_junk.cbz"},   {"cbr", "err_junk.cbr"},
    };
    for (const auto& c : junk) {
        const fs::path p = gen / c.name;
        check(write_zeros(p, 4096), c.name);
        const std::string ps = p.u8string();
        bool loaded = true;
        LoadErrorKind kind = LoadErrorKind::None;
        std::string err;
        if (std::strcmp(c.ext, "epub") == 0) {
            EPUBBook b; loaded = b.load(ps); kind = b.load_error_kind(); err = b.get_error();
        } else if (std::strcmp(c.ext, "mobi") == 0) {
            mobi::MobiBook b; loaded = b.load(ps); kind = b.load_error_kind(); err = b.get_error();
        } else if (std::strcmp(c.ext, "chm") == 0) {
            CHMBook b; loaded = b.load(ps); kind = b.load_error_kind(); err = b.get_error();
        } else if (std::strcmp(c.ext, "djvu") == 0) {
            DjVuBook b; loaded = b.load(ps); kind = b.load_error_kind(); err = b.get_error();
        } else if (std::strcmp(c.ext, "cbz") == 0) {
            CBZBook b; loaded = b.load(ps); kind = b.load_error_kind(); err = b.get_error();
        } else {
            CBRBook b; loaded = b.load(ps); kind = b.load_error_kind(); err = b.get_error();
        }
        check(!loaded, (std::string(c.name) + " rejected").c_str());
        check(kind == LoadErrorKind::Corrupt, (std::string(c.name) + " kind=Corrupt").c_str());
        check(!err.empty(), (std::string(c.name) + " error non-empty").c_str());
    }

    // PDF 依赖动态 pdfium：仅要求失败 + 类别非 None（缺失 pdfium 时归 Io）。
    {
        const fs::path p = gen / "err_junk.pdf";
        check(write_zeros(p, 4096), "err_junk.pdf");
        const std::string ps = p.u8string();
        PDFBook b;
        const bool loaded = b.load(ps);
        check(!loaded, "junk pdf rejected");
        check(b.load_error_kind() != LoadErrorKind::None, "junk pdf kind set");
        std::printf("note: junk pdf kind=%d err=%s\n",
                    static_cast<int>(b.load_error_kind()), b.get_error().c_str());
        check(!b.get_error().empty(), "junk pdf error non-empty");
    }

    // 1b) 纯文档类（HTML/Markdown）空文件 → Corrupt；TXT 空文件是合法输入
    //（渲染为空段落），只要求成功打开且有一个可显示块。
    {
        const fs::path h = gen / "err_empty.html";
        check(write_zeros(h, 0), "err_empty.html");
        HtmlBook b;
        const bool loaded = b.load(h.u8string());
        check(!loaded, "empty html rejected");
        check(b.load_error_kind() == LoadErrorKind::Corrupt, "empty html kind=Corrupt");
        check(!b.get_error().empty(), "empty html error non-empty");
    }
    {
        const fs::path m = gen / "err_empty.md";
        check(write_zeros(m, 0), "err_empty.md");
        MarkdownBook b;
        const bool loaded = b.load(m.u8string());
        check(!loaded, "empty md rejected");
        check(b.load_error_kind() == LoadErrorKind::Corrupt, "empty md kind=Corrupt");
        check(!b.get_error().empty(), "empty md error non-empty");
    }
    {
        const fs::path t = gen / "err_empty.txt";
        check(write_zeros(t, 0), "err_empty.txt");
        TextBook b;
        const bool loaded = b.load(t.u8string());
        check(loaded, "empty txt accepted");
        check(b.get_spine().size() == 1, "empty txt has one chunk");
        check(b.load_error_kind() == LoadErrorKind::None, "empty txt kind=None");
    }

    // 2) 文件缺失 → NotFound（10 个格式）。
    {
        const char* names[] = {"err_missing.epub", "err_missing.mobi",
                               "err_missing.chm", "err_missing.djvu",
                               "err_missing.cbz", "err_missing.cbr",
                               "err_missing.txt", "err_missing.html",
                               "err_missing.md"};
        for (const char* n : names) {
            const std::string ps = (gen / n).u8string();
            bool loaded = true;
            LoadErrorKind kind = LoadErrorKind::None;
            std::string err;
            if (std::strstr(n, ".epub")) { EPUBBook b; loaded = b.load(ps); kind = b.load_error_kind(); err = b.get_error(); }
            else if (std::strstr(n, ".mobi")) { mobi::MobiBook b; loaded = b.load(ps); kind = b.load_error_kind(); err = b.get_error(); }
            else if (std::strstr(n, ".chm")) { CHMBook b; loaded = b.load(ps); kind = b.load_error_kind(); err = b.get_error(); }
            else if (std::strstr(n, ".djvu")) { DjVuBook b; loaded = b.load(ps); kind = b.load_error_kind(); err = b.get_error(); }
            else if (std::strstr(n, ".cbz")) { CBZBook b; loaded = b.load(ps); kind = b.load_error_kind(); err = b.get_error(); }
            else if (std::strstr(n, ".cbr")) { CBRBook b; loaded = b.load(ps); kind = b.load_error_kind(); err = b.get_error(); }
            else if (std::strstr(n, ".txt")) { TextBook b; loaded = b.load(ps); kind = b.load_error_kind(); err = b.get_error(); }
            else if (std::strstr(n, ".html")) { HtmlBook b; loaded = b.load(ps); kind = b.load_error_kind(); err = b.get_error(); }
            else { MarkdownBook b; loaded = b.load(ps); kind = b.load_error_kind(); err = b.get_error(); }
            check(!loaded, (std::string(n) + " missing rejected").c_str());
            check(kind == LoadErrorKind::NotFound,
                  (std::string(n) + " kind=NotFound").c_str());
            check(!err.empty(), (std::string(n) + " error non-empty").c_str());
        }
    }

    // 3) DRM MOBI：复制真实样本并改写 record0 的 encryption_type（BE16 @ rec0+12）→ Encrypted。
    // 优先真实 .mobi 书（探针 .azw3 可能带其他构造缺陷，避免误判类别）。
    std::string mobi_sample = find_smallest(td, {".mobi"});
    if (mobi_sample.empty()) mobi_sample = find_smallest(td, {".azw", ".azw3", ".prc"});
    if (mobi_sample.empty()) {
        std::printf("SKIP: no MOBI sample under %s\n", td.c_str());
    } else {
        const fs::path dst = gen / "err_drm.mobi";
        fs::copy_file(fs::u8path(mobi_sample), dst, fs::copy_options::overwrite_existing, ec);
        check(!ec, "copy mobi sample");
        if (!ec) {
            std::fstream f(dst, std::ios::binary | std::ios::in | std::ios::out);
            unsigned char hdr[82] = {0};
            f.read(reinterpret_cast<char*>(hdr), sizeof(hdr));
            check(f.gcount() == static_cast<std::streamsize>(sizeof(hdr)), "read pdb header");
            const uint32_t rec0 = be32(hdr + 78);
            const uint64_t fsz = fs::file_size(dst, ec);
            check(rec0 + 14ull <= fsz, "rec0 offset in range");
            if (rec0 + 14ull <= fsz) {
                const unsigned char enc[2] = {0x00, 0x01};   // BE16 = 1（DRM）
                f.seekp(static_cast<std::streamoff>(rec0 + 12));
                f.write(reinterpret_cast<const char*>(enc), 2);
                f.close();
                mobi::MobiBook b;
                const bool loaded = b.load(dst.u8string());
                check(!loaded, "drm mobi rejected");
                check(b.load_error_kind() == LoadErrorKind::Encrypted,
                      "drm mobi kind=Encrypted");
                check(b.get_error().find("DRM") != std::string::npos,
                      "drm mobi error mentions DRM");
            }
        }
    }

    // 3b) 分类装配：文件不可达 → FS-01/Probe；文件可读但容器无效 → ZIP-01/Container。
    //     这两条不能互换——曾出现「文件不存在」的标题配「zipinit failed」的细节，
    //     标题与结构化失败不同源（只在早期失败路径可见）。
    {
        EPUBBook missing;
        const std::string ghost = (gen / "no_such_book.epub").u8string();
        check(!missing.load(ghost), "missing path fails to load");
        check(missing.load_failure().code == std::string("FS-01"), "missing path code=FS-01");
        check(missing.load_failure().stage == bookfail::LoadErrorStage::Probe,
               "missing path stage=Probe");
        check(missing.load_error_kind() == LoadErrorKind::NotFound, "missing path kind=NotFound");
        check(!missing.load_failure().file.empty(), "missing path records the file");

        EPUBBook junk;
        const std::string junk_path = (gen / "err_junk.epub").u8string();
        check(!junk.load(junk_path), "junk zip fails to load");
        check(junk.load_failure().code == std::string("ZIP-01"), "junk zip code=ZIP-01");
        check(junk.load_failure().stage == bookfail::LoadErrorStage::Container,
               "junk zip stage=Container");
    }

    // 4) E 轨道：结构化失败信息——稳定码 + 阶段 + 原始消息与 get_error() 一致。
    //    全零容器在各自解析器的失败点被标注（EPUB ZIP-01 / MOBI / CHM）；
    //    未标注的解析器由 bookfail::default_code(kind) 兜底，不在此强制断言。
    {
        struct CodeCase { const char* ext; const char* file; const char* code; };
        const CodeCase cases[] = {
            {"epub", "err_junk.epub", "ZIP-01"},
            {"mobi", "err_junk.mobi", "MOBI-01"},
            {"chm",  "err_junk.chm",  "CHM-01"},
        };
        for (const auto& c : cases) {
            const fs::path cp = gen / c.file;
            const std::string ps = cp.u8string();
            std::shared_ptr<Book> b;
            if (std::strcmp(c.ext, "epub") == 0) b = std::make_shared<EPUBBook>();
            else if (std::strcmp(c.ext, "mobi") == 0) b = std::make_shared<mobi::MobiBook>();
            else b = std::make_shared<CHMBook>();
            const bool loaded = b->load(ps);
            check(!loaded, "structure case must fail to load");
            const bookfail::LoadFailure& f = b->load_failure();
            check(f.code == c.code, std::string("stable code ") + c.code);
            check(f.stage != bookfail::LoadErrorStage::None, "failure stage annotated");
            check(f.message == b->get_error(), "failure message mirrors get_error()");
            check(!f.file.empty(), "failure file non-empty");
            check(bookfail::stage_name(f.stage)[0] != 0, "stage has a stable name");
        }
    }

    std::printf("test_book_errors: %d passed, %d failed\n", g_pass, g_fail);
    if (!sr_test::cleanup_temp("book_errors", "test_book_errors")) {
        std::printf("FAIL: temp artifacts not cleaned\n");
        ++g_fail;
    }
    return g_fail ? 1 : 0;
}
