#include "book_factory.h"
#include "epub_book.h"
#include "mobi_book.h"
#include "djvu_book.h"
#include "txt_book.h"
#include "html_book.h"
#include "markdown_book.h"
#include "cbz_book.h"
#include "cbr_book.h"
#include "chm_book.h"
#include "pdf_book.h"
#include "text_util.h"
#include <cctype>
#include <cstring>
#include <fstream>
#include <vector>

namespace {

    // 取小写扩展名（含点）；无扩展名返回空
    std::string lower_ext(const std::string& path) {
        const size_t pos = path.find_last_of('.');
        if (pos == std::string::npos) return {};
        std::string ext = path.substr(pos);
        for (auto& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return ext;
    }

    // 读文件头（魔数嗅探用）；失败/空文件返回空。路径经 os_path 边界（UTF-8）。
    std::vector<uint8_t> read_head(const std::string& path, size_t n) {
        std::ifstream f(bookutil::os_path(path), std::ios::binary);
        if (!f) return {};
        std::vector<uint8_t> h(n);
        f.read(reinterpret_cast<char*>(h.data()), static_cast<std::streamsize>(n));
        h.resize(static_cast<size_t>(f.gcount()));
        return h;
    }

    bool starts(const std::vector<uint8_t>& h, const char* m, size_t off = 0) {
        const size_t len = std::strlen(m);
        if (h.size() < off + len) return false;
        return std::memcmp(h.data() + off, m, len) == 0;
    }

    // EPUB 规范：mimetype 条目必须无压缩且为第一个条目 → 数据落在固定偏移
    bool is_epub_zip(const std::vector<uint8_t>& h) {
        if (h.size() < 58) return false;
        if (std::memcmp(h.data() + 30, "mimetype", 8) != 0) return false;
        return std::memcmp(h.data() + 38, "application/epub+zip", 20) == 0;
    }

} // anonymous namespace

std::shared_ptr<Book> BookFactory::create(const std::string& path) {
    const std::string ext = lower_ext(path);
    // 需覆盖偏移 60..67 的 "BOOKMOBI"（PalmDB 头）；读 64 字节会让嗅探恒为 false
    const std::vector<uint8_t> head = read_head(path, 72);

    // ---------- 魔数嗅探优先（扩展名不可信：实测存在 .cbr 实为 ZIP 等情况） ----------
    if (!head.empty()) {
        if (starts(head, "AT&TFORM")) return std::make_shared<DjVuBook>();
        if (starts(head, "ITSF"))     return std::make_shared<CHMBook>();
        if (starts(head, "%PDF"))     return std::make_shared<PDFBook>();
        if (starts(head, "Rar!"))     return std::make_shared<CBRBook>();   // 第 8 字节区分 RAR4/RAR5
        if (starts(head, "PK\x03\x04") || starts(head, "PK\x05\x06") || starts(head, "PK\x07\x08")) {
            if (is_epub_zip(head)) return std::make_shared<EPUBBook>();
            return std::make_shared<CBZBook>();   // ZIP 而非 EPUB：按 CBZ（覆盖伪装 .cbr/.epub）
        }
        if (head.size() >= 68 && std::memcmp(head.data() + 60, "BOOKMOBI", 8) == 0)
            return std::make_shared<mobi::MobiBook>();   // PalmDB 容器：MOBI/AZW/AZW3/PRC
    }

    // ---------- 扩展名兜底（纯文本类无可靠魔数） ----------
    if (ext == ".epub") return std::make_shared<EPUBBook>();
    if (ext == ".mobi" || ext == ".azw" || ext == ".azw3" || ext == ".prc")
        return std::make_shared<mobi::MobiBook>();
    if (ext == ".djvu" || ext == ".djv") return std::make_shared<DjVuBook>();
    if (ext == ".txt" || ext == ".log") return std::make_shared<TextBook>();
    if (ext == ".md" || ext == ".markdown")
        return std::make_shared<MarkdownBook>();
    if (ext == ".html" || ext == ".xhtml" || ext == ".htm" || ext == ".xht")
        return std::make_shared<HtmlBook>();
    if (ext == ".cbz" || ext == ".zip") return std::make_shared<CBZBook>();
    if (ext == ".cbr") return std::make_shared<CBRBook>();
    if (ext == ".chm") return std::make_shared<CHMBook>();
    if (ext == ".pdf") return std::make_shared<PDFBook>();

    // 无已知扩展名：内容以 '<'（忽略 BOM/空白）开头时按 HTML 处理
    for (size_t i = 0; i < head.size() && i < 8; ++i) {
        const uint8_t c = head[i];
        if (c == 0xEF || c == 0xBB || c == 0xBF || c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
        if (c == '<') return std::make_shared<HtmlBook>();
        break;
    }
    return nullptr;
}

bool BookFactory::is_supported(const std::string& path) {
    return create(path) != nullptr;
}
