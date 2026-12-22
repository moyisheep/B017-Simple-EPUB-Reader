#include "BookFactory.h"
#include "EPUBBook.h"
#include "MobiBook.h"
#include "DjvuBook.h"
#include "TxtBook.h"
#include "HtmlBook.h"
#include "MarkdownBook.h"
#include "CbzBook.h"
#include "CbrBook.h"
#include "CHMBook.h"
#include "PdfBook.h"
#include "TextUtil.h"
#include <miniz/miniz.h>
#include <cctype>
#include <cstring>
#include <cstdio>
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

    // EPUB OCF 中央目录兜底：规范要求容器必含 META-INF/container.xml。
    // 实测语料（如出版社工具打包的书）会把 mimetype 排在目录项之后、甚至压缩
    // 存储，破坏"物理第一"快速嗅探假设——这类书此前被误判为 CBZ（zip 内每个
    // 图片都成了"章节"，正文 xhtml 永不进 spine → 目录错乱 + 满屏图片无文字）。
    // 仅在快速嗅探未命中时调用：开销 = 一次中央目录解析（不读条目数据）。
    // 判据用 container.xml 而非 mimetype 内容：前者是 OCF 强制入口，后者在这类
    // 包里可能压缩（解压读内容代价高）；CBZ/CBR 漫画包几乎不可能含该固定路径。
    bool zip_has_container_xml(const std::string& path) {
        FILE* f = bookutil::fopen_utf8(path, "rb");
        if (!f) return false;
        bookutil::fseek64(f, 0, SEEK_END);
        const long long fsz = bookutil::ftell64(f);
        bookutil::fseek64(f, 0, SEEK_SET);
        mz_zip_archive z;
        std::memset(&z, 0, sizeof(z));
        bool found = false;
        if (fsz > 0 && mz_zip_reader_init_cfile(&z, f, static_cast<mz_uint64>(fsz), 0)) {
            found = mz_zip_reader_locate_file(&z, "META-INF/container.xml",
                nullptr, 0) >= 0;
            mz_zip_reader_end(&z);
        }
        std::fclose(f);
        return found;
    }

    // 内存来源版的 EPUB 兜底嗅探：不落地，直接在缓冲上开一次中央目录。
    bool zip_mem_has_container_xml(const std::uint8_t* data, std::size_t size) {
        if (!data || size == 0) return false;
        mz_zip_archive z;
        std::memset(&z, 0, sizeof(z));
        bool found = false;
        if (mz_zip_reader_init_mem(&z, data, size, 0)) {
            found = mz_zip_reader_locate_file(&z, "META-INF/container.xml", nullptr, 0) >= 0;
            mz_zip_reader_end(&z);
        }
        return found;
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
            if (is_epub_zip(head) || zip_has_container_xml(path)) {
                return std::make_shared<EPUBBook>();
            }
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

std::shared_ptr<Book> BookFactory::create_memory(const std::string& name_hint,
                                               const std::uint8_t* data,
                                               std::size_t size) {
    const std::string ext = lower_ext(name_hint);
    std::vector<uint8_t> head;
    if (data && size) head.assign(data, data + std::min<std::size_t>(size, 72));

    // 与路径版同一条嗅探顺序：魔数优先，扩展名兜底。
    // 只返回真正支持内存来源的实现（TXT/MD/HTML/EPUB/CBZ）；
    // 其余格式返回 nullptr，调用方必须回退到路径来源，不得因换通道静默丢掉解析覆盖。
    if (!head.empty()) {
        if (starts(head, "AT&TFORM")) return nullptr;   // DjVu：仅路径来源（归 SIMP-13）
        if (starts(head, "ITSF"))     return std::make_shared<CHMBook>();
        if (starts(head, "%PDF"))     return std::make_shared<PDFBook>();
        if (starts(head, "Rar!"))     return nullptr;   // CBR：解码器吃连续缓冲，仅路径来源
        if (starts(head, "PK\x03") || starts(head, "PK\x05\x06") || starts(head, "PK\x07\x08")) {
            if (is_epub_zip(head) || zip_mem_has_container_xml(data, size))
                return std::make_shared<EPUBBook>();
            return std::make_shared<CBZBook>();
        }
        if (head.size() >= 68 && std::memcmp(head.data() + 60, "BOOKMOBI", 8) == 0)
            return std::make_shared<mobi::MobiBook>();
    }

    if (ext == ".epub") return std::make_shared<EPUBBook>();
    if (ext == ".mobi" || ext == ".azw" || ext == ".azw3" || ext == ".prc")
        return std::make_shared<mobi::MobiBook>();
    if (ext == ".djvu" || ext == ".djv") return nullptr;   // 归 SIMP-13
    if (ext == ".txt" || ext == ".log") return std::make_shared<TextBook>();
    if (ext == ".md" || ext == ".markdown") return std::make_shared<MarkdownBook>();
    if (ext == ".html" || ext == ".xhtml" || ext == ".htm" || ext == ".xht")
        return std::make_shared<HtmlBook>();
    if (ext == ".cbz" || ext == ".zip") return std::make_shared<CBZBook>();
    if (ext == ".cbr") return nullptr;
    if (ext == ".chm") return std::make_shared<CHMBook>();
    if (ext == ".pdf") return std::make_shared<PDFBook>();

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
