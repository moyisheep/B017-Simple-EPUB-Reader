#include "../Render/HeadlessRenderer.h"
#include "../App/AppSettings.h"
#include "../App/PgMath.h"        // 页码语义诊断：pgmath 不变量（header-only，只读核对）
#include "../Core/Theme.h"
#include "../Core/Lang.h"
#include "../Book/TextUtil.h"
#include "../Platform/Platform.h"
#include "../Platform/OutputDir.h"

#include "../Book/TxtBook.h"
#include "../Book/HtmlBook.h"
#include "../Book/MarkdownBook.h"
#include "../Book/EPUBBook.h"
#include "../Book/MobiBook.h"
#include "../Book/CHMBook.h"
#include "../Book/CbrBook.h"
#include "../Book/CbzBook.h"
// DJVUBook.h 仅依赖标准头（miniz/stb 是其 .cpp 的私有依赖，core 已无条件编译该 TU），
// 这里直接包含；对应分区在 fixture 缺失时打印 [SKIP]。
#include "../Book/DjvuBook.h"
#include "../Book/PdfBook.h"
#include "../Book/FontObfuscation.h"
#include "../Book/BookSource.h"
#include "../Engine/MathLayout.h"   // EPUB 修复批次：SVG 外部图片 data URI 内联工具

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>
#include "TempDir.h"

AppSettings g_cfg;

// fixture 目录：argv[1] > SR_TEST_FIXTURES > <temp>/sr_test_fixtures。
// 产物目录：SR_TEST_OUT > <cwd>/test-output。产物保留，测试不做删除。
static bool dir_exists(const std::string& p) {
    std::error_code ec;
    return std::filesystem::exists(p, ec);
}

// assert 在 NDEBUG(Release) 下被编译掉时本函数会变成未引用，显式标注避免 C4505。
[[maybe_unused]] static std::string wrap_theme_html(const std::string& body_html, int theme_id, const std::string& label) {
    theme::apply(theme_id);
    const ColorRGBA8 bg = theme::current().window_bg;
    const ColorRGBA8 fg = theme::current().text_primary;
    auto hex_rgb = [](const ColorRGBA8& c) {
        char buf[16];
        std::snprintf(buf, sizeof(buf), "#%02x%02x%02x", c.r, c.g, c.b);
        return std::string(buf);
    };
    const std::string bg_hex = hex_rgb(bg);
    const std::string fg_hex = hex_rgb(fg);
    const std::string card_bg = (theme_id == theme::DARK) ? "#2b2b2b" :
                                (theme_id == theme::SEPIA) ? "#eee0c5" : "#f2f5fa";
    const std::string border_c = (theme_id == theme::DARK) ? "#555555" : "#b8c4d4";

    return "<!DOCTYPE html><html><head><meta charset='utf-8'><style>"
           "body{margin:16px;background:" + bg_hex + ";color:" + fg_hex + ";font-family:sans-serif;font-size:16px;}"
           "h1{font-size:22px;border-bottom:2px solid " + border_c + ";padding-bottom:6px;}"
           ".box{background:" + card_bg + ";border:1px solid " + border_c + ";padding:10px;margin:10px 0;}"
           "</style></head><body>"
           "<div class='box'><strong>Theme: " + label + "</strong></div>" +
           body_html + "</body></html>";
}

int main_impl(const std::vector<std::string>& args);

int main(int argc, char** argv) {
    return main_impl(std::vector<std::string>(argv, argv + argc));
}

namespace {
// load_from_html 是 protected（供派生格式复用）：用薄派生把入口打开，
// 直接验证「片段壳判定」本身，不经过 Markdown 等上层格式。
struct HtmlBookProbe : HtmlBook {
    using HtmlBook::load_from_html;
    using HtmlBook::set_paths;
};

std::size_t count_ci(const std::string& hay, const char* needle) {
    std::size_t pos = 0, n = 0;
    while ((pos = bookutil::ascii_find_ci(hay, needle, pos)) != std::string::npos) {
        ++n;
        ++pos;
    }
    return n;
}

// ==================== SIMP-110 合成夹具（全部走内存，不落盘） ====================
namespace simp110 {

void put16(std::vector<uint8_t>& v, uint16_t x) {
    v.push_back(static_cast<uint8_t>(x >> 8));
    v.push_back(static_cast<uint8_t>(x & 0xFF));
}
void put32(std::vector<uint8_t>& v, uint32_t x) {
    v.push_back(static_cast<uint8_t>(x >> 24));
    v.push_back(static_cast<uint8_t>(x >> 16));
    v.push_back(static_cast<uint8_t>(x >> 8));
    v.push_back(static_cast<uint8_t>(x & 0xFF));
}
uint32_t crc32_bytes(const uint8_t* p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i) {
        c ^= p[i];
        for (int k = 0; k < 8; ++k)
            c = (c & 1) ? ((c >> 1) ^ 0xEDB88320u) : (c >> 1);
    }
    return ~c;
}

struct ZipEntry {
    std::string name;
    std::vector<uint8_t> data;
    uint16_t flags = 0;
};
std::vector<uint8_t> build_zip(const std::vector<ZipEntry>& entries) {
    std::vector<uint8_t> out;
    auto le16 = [&out](uint16_t x) { out.push_back(x & 0xFF); out.push_back(x >> 8); };
    auto le32 = [&out](uint32_t x) {
        out.push_back(x & 0xFF); out.push_back((x >> 8) & 0xFF);
        out.push_back((x >> 16) & 0xFF); out.push_back(x >> 24);
    };
    struct CD { uint32_t crc, size, off; uint16_t flags, nlen; };
    std::vector<CD> cd;
    for (const auto& e : entries) {
        const uint32_t off = static_cast<uint32_t>(out.size());
        const uint32_t crc = crc32_bytes(e.data.data(), e.data.size());
        le32(0x04034b50u); le16(20); le16(e.flags);
        le16(0); le16(0); le16(0);
        le32(crc); le32(static_cast<uint32_t>(e.data.size()));
        le32(static_cast<uint32_t>(e.data.size()));
        le16(static_cast<uint16_t>(e.name.size())); le16(0);
        out.insert(out.end(), e.name.begin(), e.name.end());
        out.insert(out.end(), e.data.begin(), e.data.end());
        cd.push_back({crc, static_cast<uint32_t>(e.data.size()), off, e.flags,
                      static_cast<uint16_t>(e.name.size())});
    }
    const uint32_t cd_off = static_cast<uint32_t>(out.size());
    for (size_t i = 0; i < entries.size(); ++i) {
        le32(0x02014b50u); le16(20); le16(20);
        le16(cd[i].flags); le16(0); le16(0); le16(0);
        le32(cd[i].crc); le32(cd[i].size); le32(cd[i].size);
        le16(cd[i].nlen); le16(0); le16(0); le16(0);
        le16(0); le32(0); le32(cd[i].off);
        out.insert(out.end(), entries[i].name.begin(), entries[i].name.end());
    }
    const uint32_t cd_size = static_cast<uint32_t>(out.size()) - cd_off;
    le32(0x06054b50u); le16(0); le16(0);
    le16(static_cast<uint16_t>(entries.size()));
    le16(static_cast<uint16_t>(entries.size()));
    le32(cd_size); le32(cd_off); le16(0);
    return out;
}

std::string build_pdf(bool with_text) {
    const std::string body = with_text
        ? "BT /F1 12 Tf 20 100 Td (Hello) Tj ET"
        : "0 0 1 rg 10 10 20 20 re f";
    std::vector<std::string> objs = {
        "<< /Type /Catalog /Pages 2 0 R >>",
        "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 200 200] /Contents 4 0 R "
        "/Resources << /Font << /F1 5 0 R >> >> >>",
        "<< /Length " + std::to_string(body.size()) + " >>\nstream\n" + body + "\nendstream",
        "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"
    };
    std::string out = "%PDF-1.4\n";
    std::vector<size_t> offs;
    for (size_t i = 0; i < objs.size(); ++i) {
        offs.push_back(out.size());
        out += std::to_string(i + 1) + " 0 obj\n" + objs[i] + "\nendobj\n";
    }
    const size_t xref = out.size();
    out += "xref\n0 " + std::to_string(objs.size() + 1) + "\n0000000000 65535 f \n";
    for (size_t o : offs) {
        char b[32];
        std::snprintf(b, sizeof(b), "%010zu 00000 n \n", o);
        out += b;
    }
    out += "trailer\n<< /Size " + std::to_string(objs.size() + 1) +
           " /Root 1 0 R >>\nstartxref\n" + std::to_string(xref) + "\n%%EOF\n";
    return out;
}

const char* kEpubContainer =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    "<container xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\" version=\"1.0\">\n"
    "<rootfiles><rootfile full-path=\"OEBPS/content.opf\" "
    "media-type=\"application/oebps-package+xml\"/></rootfiles></container>\n";
const char* kEpubOpf =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    "<package xmlns=\"http://www.idpf.org/2007/opf\" version=\"3.0\" unique-identifier=\"uid\">\n"
    "<metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\">\n"
    "<dc:identifier id=\"uid\">urn:uuid:12345678-1234-1234-1234-123456789012</dc:identifier>\n"
    "<dc:title>Test EPUB</dc:title><dc:creator>Author</dc:creator><dc:language>en</dc:language>\n"
    "</metadata>\n<manifest>\n"
    "<item id=\"ch1\" href=\"chapter.xhtml\" media-type=\"application/xhtml+xml\"/>\n"
    "<item id=\"font1\" href=\"font.ttf\" media-type=\"font/ttf\"/>\n"
    "</manifest>\n<spine><itemref idref=\"ch1\"/></spine>\n</package>\n";
const char* kEpubChapter =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    "<html xmlns=\"http://www.w3.org/1999/xhtml\"><head><title>Ch</title></head>"
    "<body><h1>Chapter One</h1><p>Hello EPUB text.</p></body></html>\n";

std::vector<uint8_t> build_font_plain() {
    std::vector<uint8_t> plain(1200, 0);
    plain[0] = 'O'; plain[1] = 'T'; plain[2] = 'T'; plain[3] = 'O';
    // sfnt 头：numTables=1，searchRange/entrySelector/rangeShift 任意
    plain[5] = 1;
    plain[7] = 0x10;
    // 唯一表目录项：tag "head"，offset 28，length 16
    plain[12] = 'h'; plain[13] = 'e'; plain[14] = 'a'; plain[15] = 'd';
    plain[27] = 28;
    plain[31] = 16;
    for (size_t i = 1040; i < plain.size(); ++i)
        plain[i] = static_cast<uint8_t>(i & 0xFF);
    return plain;
}
std::vector<uint8_t> build_font_obfuscated(const std::vector<uint8_t>& plain) {
    std::vector<uint8_t> obf = plain;
    obf::deobfuscate(obf, "12345678123412341234123456789012", true);
    return obf;
}
std::vector<uint8_t> build_epub(const std::string& encryption_xml,
                                bool include_font) {
    std::vector<ZipEntry> es;
    es.push_back({"mimetype", std::vector<uint8_t>{'a','p','p','l','i','c','a','t','i','o','n','/','e','p','u','b','+','z','i','p'}, 0});
    es.push_back({"META-INF/container.xml", std::vector<uint8_t>(kEpubContainer, kEpubContainer + std::strlen(kEpubContainer)), 0});
    es.push_back({"OEBPS/content.opf", std::vector<uint8_t>(kEpubOpf, kEpubOpf + std::strlen(kEpubOpf)), 0});
    es.push_back({"OEBPS/chapter.xhtml", std::vector<uint8_t>(kEpubChapter, kEpubChapter + std::strlen(kEpubChapter)), 0});
    if (include_font) {
        const auto obf = build_font_obfuscated(build_font_plain());
        es.push_back({"OEBPS/font.ttf", obf, 0});
    }
    if (!encryption_xml.empty())
        es.push_back({"META-INF/encryption.xml",
                      std::vector<uint8_t>(encryption_xml.begin(), encryption_xml.end()), 0});
    return build_zip(es);
}
std::string epub_enc_xml(const std::string& uri, const std::string& algorithm) {
    return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
           "<encryption xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\" "
           "xmlns:enc=\"http://www.w3.org/2001/04/xmlenc#\">\n"
           "<enc:EncryptedData>\n"
           "<enc:EncryptionMethod Algorithm=\"" + algorithm + "\"/>\n"
           "<enc:CipherData><enc:CipherReference URI=\"" + uri + "\"/></enc:CipherData>\n"
           "</enc:EncryptedData>\n</encryption>\n";
}

std::vector<uint8_t> build_mobi(bool with_exth, uint32_t cover_offset) {
    const std::string text = "<html><body><h1>One</h1><p>Hello MOBI text</p></body></html>";
    const std::string title = "Test MOBI";
    const std::vector<uint8_t> img1 = {0x89,'P','N','G',0x0D,0x0A,0x1A,0x0A,'1'};
    const std::vector<uint8_t> img2 = {0x89,'P','N','G',0x0D,0x0A,0x1A,0x0A,'2'};

    std::vector<uint8_t> exth;
    if (with_exth) {
        const std::string author = "Author";
        std::vector<uint8_t> r100;
        put32(r100, 100); put32(r100, static_cast<uint32_t>(8 + author.size()));
        r100.insert(r100.end(), author.begin(), author.end());
        std::vector<uint8_t> r201;
        put32(r201, 201); put32(r201, 12); put32(r201, cover_offset);
        const uint32_t total = static_cast<uint32_t>(12 + r100.size() + r201.size());
        exth.insert(exth.end(), {'E','X','T','H'});
        put32(exth, total); put32(exth, 2);
        exth.insert(exth.end(), r100.begin(), r100.end());
        exth.insert(exth.end(), r201.begin(), r201.end());
    }

    std::vector<uint8_t> rec0;
    put16(rec0, 1);           // compression = none
    put16(rec0, 0);
    put32(rec0, static_cast<uint32_t>(text.size()));
    put16(rec0, 1);           // text record count
    put16(rec0, 4096);
    put16(rec0, 0);           // encryption_type
    put16(rec0, 0);
    const size_t mobi_off = rec0.size();
    std::vector<uint8_t> mobi(232, 0);
    std::memcpy(mobi.data(), "MOBI", 4);
    auto w32 = [&](size_t off, uint32_t v) {
        mobi[off] = uint8_t(v >> 24); mobi[off+1] = uint8_t(v >> 16);
        mobi[off+2] = uint8_t(v >> 8); mobi[off+3] = uint8_t(v & 0xFF);
    };
    w32(4, 232);
    w32(8, 2);
    w32(12, 65001);
    w32(20, 6);               // file version 6
    w32(64, 2);               // first non-book index
    w32(68, static_cast<uint32_t>(mobi_off + 232 + exth.size())); // full_name_offset
    w32(72, static_cast<uint32_t>(title.size()));
    w32(92, 2);               // first_image_index
    w32(112, with_exth ? 0x40u : 0u); // exth_flags
    rec0.insert(rec0.end(), mobi.begin(), mobi.end());
    rec0.insert(rec0.end(), exth.begin(), exth.end());
    rec0.insert(rec0.end(), title.begin(), title.end());

    std::vector<std::vector<uint8_t>> recs;
    recs.push_back(std::move(rec0));
    recs.push_back(std::vector<uint8_t>(text.begin(), text.end()));
    recs.push_back(img1);
    recs.push_back(img2);

    std::vector<uint8_t> out(78, 0);
    std::memcpy(out.data(), "SIMP110MOBI", 11);
    std::memcpy(out.data() + 60, "BOOK", 4);
    std::memcpy(out.data() + 64, "MOBI", 4);
    out[76] = static_cast<uint8_t>(recs.size() >> 8);
    out[77] = static_cast<uint8_t>(recs.size() & 0xFF);
    uint32_t off = static_cast<uint32_t>(78 + recs.size() * 8);
    std::vector<uint8_t> table;
    for (const auto& r : recs) {
        put32(table, off);
        table.push_back(0);
        table.insert(table.end(), {0, 0, 0});
        off += static_cast<uint32_t>(r.size());
    }
    out.insert(out.end(), table.begin(), table.end());
    for (const auto& r : recs) out.insert(out.end(), r.begin(), r.end());
    return out;
}

bool has_feature(const BookFormatInfo& fi, const char* key) {
    return std::find(fi.features.begin(), fi.features.end(), key) != fi.features.end();
}

} // namespace simp110
} // namespace

int main_impl(const std::vector<std::string>& args) {
    const std::string fix = [&args] {
        std::filesystem::path p;
        if (args.size() > 1) p = std::filesystem::path(args[1]);
        else if (const char* env = std::getenv("SR_TEST_FIXTURES")) p = std::filesystem::path(env);
        else p = sr_test::temp_root("formats_and_render");
        std::error_code ec;
        std::filesystem::create_directories(p, ec);
        return p.string();
    }();
    const std::string out = [&] {
        std::filesystem::path p;
        if (const char* env = std::getenv("SR_TEST_OUT")) p = std::filesystem::path(env);
        else p = plat::output_dir("formats-render");
        std::error_code ec;
        std::filesystem::create_directories(p, ec);
        return p.string();
    }();
    std::cout << "fixtures: " << fix << "\n  outputs: " << out << "\n";

    // 1. TXTBook
    if (dir_exists(fix + "/sample.txt")) {
        TextBook tb;
        assert(tb.load(fix + "/sample.txt"));
        assert(tb.get_spine().size() >= 2);
        assert(!tb.get_ocf_package().toc.empty());
        // get_total_words() is optional (base returns 0 if not overridden)
        const std::string ch0 = tb.get_string(tb.get_spine()[0].href);
        const std::string ch1 = tb.get_string(tb.get_spine()[1].href);
        assert(ch0.find("SimpleReader is a lightweight multi-format reader.") != std::string::npos);
        assert(ch1.find("Second chapter content") != std::string::npos);
        assert(render::render_html_to_ppm(ch0, out + "/01_txt_ch1.ppm", 720, 480));
        std::cout << "[PASS] TXTBook: spine=" << tb.get_spine().size()
                  << " toc=" << tb.get_ocf_package().toc.size()
                  << " words=" << tb.get_total_words() << "\n";
    } else {
        std::cout << "[SKIP] TXTBook (no " << fix << "/sample.txt)\n";
    }

    // 2. HtmlBook
    if (dir_exists(fix + "/sample.html")) {
        HtmlBook hb;
        assert(hb.load(fix + "/sample.html"));
        assert(!hb.get_spine().empty());
        const std::string html = hb.get_string(hb.get_spine()[0].href);
        assert(html.find("SimpleReader HTML") != std::string::npos);
        assert(render::render_html_to_ppm(html, out + "/02_html.ppm", 720, 560));
        std::cout << "[PASS] HtmlBook: title=\"" << hb.get_title() << "\"\n";
    } else {
        std::cout << "[SKIP] HtmlBook (no " << fix << "/sample.html)\n";
    }

    // 2b. <body 判定：原地大小写不敏感查找 vs 旧的「拷全文小写后 find」
    //     （去掉整册小写副本这一笔的等价性判据：位置逐个相同）
    {
        int fails = 0;
        auto require = [&](bool ok, const std::string& what) {
            if (ok) return;
            std::cerr << "[FAIL] body scan: " << what << "\n";
            ++fails;
        };
        // 旧实现：整份拷一份再逐字符 ASCII 小写，然后 find
        auto legacy_find = [](const std::string& hay, const std::string& needle) {
            std::string low = hay;
            for (auto& c : low)
                if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            return low.find(needle);
        };

        int samples = 0;
        const std::vector<std::string> inputs = {
            "<html><body><p>x</p></body></html>",
            "<HTML><BODY CLASS='a'><P>X</P></BODY></HTML>",
            "<html><BoDy><p>x</p></bOdY></html>",
            "<html><body class='x'><p>x</p></body></html>",
            "<p>无 body 的片段</p>",
            "<html><head></head><p>x</p></html>",
            "<html><bod",
            "<html><BOD",
            "",
            "<BODY>",
            "<bodyX>",
            "<html><body><body></body></html>",
            "<html><head><style>/*<body*/</style></head></html>",
            "<html><body><p>x</p></body></html><bod",
        };
        for (const auto& s : inputs) {
            ++samples;
            const std::size_t a = bookutil::ascii_find_ci(s, "<body");
            const std::size_t b = legacy_find(s, "<body");
            require(a == b, "位置不一致 len=" + std::to_string(s.size()) + " new=" + std::to_string(a) +
                                " legacy=" + std::to_string(b));
        }
        // 尾部不足 needle 长度必须 npos；恰好剩 5 字节要报同一位置
        {
            const std::string tail = "<html><xyz></xyz><bod";
            ++samples;
            require(bookutil::ascii_find_ci(tail, "<bodX") == std::string::npos, "尾部不足 needle 长度须 npos");
            require(bookutil::ascii_find_ci(tail, "<bod") == tail.size() - 4, "尾部恰好 4 字节须报同一位置");
        }
        // from 参数（计数用）：多次查找的命中数与旧实现相同
        {
            const std::string multi = "<body>a<BODY>b<BoDy>c";
            const std::string multi_low = bookutil::ascii_lower(multi);
            std::size_t p_new = 0, p_old = 0;
            int n_new = 0, n_old = 0;
            while ((p_new = bookutil::ascii_find_ci(multi, "<body", p_new)) != std::string::npos) { ++n_new; ++p_new; }
            while ((p_old = multi_low.find("<body", p_old)) != std::string::npos) { ++n_old; ++p_old; }
            ++samples;
            require(n_new == 3 && n_old == 3,
                    "多次查找计数不一致 new=" + std::to_string(n_new) + " legacy=" + std::to_string(n_old));
        }
        // 确定性随机压测：位置（含 npos）逐个比对，并要求真出现过命中
        {
            unsigned int st = 20261221u;
            auto rnd = [&st]() { st = st * 1664525u + 1013904223u; return st >> 16; };
            static const char kAlpha[] = "<>bodyBODY /x\n";
            int mism = 0, hits = 0;
            for (int iter = 0; iter < 400; ++iter) {
                std::string s;
                const int len = static_cast<int>(rnd() % 200u);
                s.reserve(static_cast<std::size_t>(len));
                for (int i = 0; i < len; ++i)
                    s.push_back(kAlpha[rnd() % (sizeof(kAlpha) - 1)]);
                const std::size_t a = bookutil::ascii_find_ci(s, "<body");
                const std::size_t b = legacy_find(s, "<body");
                if (a != b) ++mism;
                if (a != std::string::npos) ++hits;
                ++samples;
            }
            require(mism == 0, "随机样本位置不一致 " + std::to_string(mism) + " 例");
            require(hits > 0, "随机样本无一命中（判据空转）");
        }
        // 片段壳：混写 <BoDy> 不得被二次包壳；无 <body 的片段仍要包一层
        {
            auto settle = [](const std::string& src, bool& ok, std::string& out) {
                HtmlBookProbe hb;
                hb.set_paths("probe.html");
                ok = hb.load_from_html(src, "probe.html");
                out = hb.get_string("#doc");
            };
            const std::string mixed = "<html><BoDy><p>x</p></bOdY></html>";
            const std::string lower = "<html><body><p>x</p></body></html>";
            const std::string frag = "<span>片段无 body</span>";
            bool ok_m = false, ok_l = false, ok_f = false;
            std::string out_m, out_l, out_f;
            settle(mixed, ok_m, out_m);
            settle(lower, ok_l, out_l);
            settle(frag, ok_f, out_f);
            ++samples;
            require(ok_m && ok_l && ok_f, "load_from_html 返回失败");
            require(out_m == mixed, "混写 <BoDy> 被二次包壳（长度 " + std::to_string(out_m.size()) + " vs " +
                                        std::to_string(mixed.size()) + "）");
            require(out_m.size() == out_l.size(), "混写与全小写结果长度不一致 " + std::to_string(out_m.size()) +
                                                      " vs " + std::to_string(out_l.size()));
            require(count_ci(out_m, "<body") == 1, "混写样本 <body 计数=" + std::to_string(count_ci(out_m, "<body")));
            require(out_f.size() > frag.size() && out_f.find(frag) != std::string::npos,
                    "无 body 片段未包壳（长度 " + std::to_string(out_f.size()) + "）");
            require(count_ci(out_f, "<body") == 1, "包壳后 <body 计数=" + std::to_string(count_ci(out_f, "<body")));
            std::cout << "[INFO] body scan: mixed(" << out_m.size() << " B) lower(" << out_l.size()
                      << " B) frag-wrapped(" << out_f.size() << " B)\n";
        }

        if (fails) {
            std::cerr << "[FAIL] body scan: " << fails << " 处\n";
            return 1;
        }
        std::cout << "[PASS] body scan: ascii_find_ci 与旧实现位置全等（样本 " << samples << "）\n";
    }

    // 3. MOBIBook
    if (dir_exists(fix + "/sample.mobi")) {
        mobi::MobiBook mb;
        if (!mb.load(fix + "/sample.mobi")) {
            std::cerr << "[FAIL] MOBIBook load error: " << mb.get_error() << "\n";
            return 1;
        }
        assert(!mb.get_spine().empty());
        const std::string html = mb.get_string(mb.get_spine()[0].href);
        assert(html.find("MOBI Parser") != std::string::npos);
        assert(render::render_html_to_ppm(html, out + "/03_mobi.ppm", 720, 480));
        std::cout << "[PASS] MOBIBook: title=\"" << mb.get_title()
                  << "\" author=\"" << mb.get_author()
                  << "\" spine=" << mb.get_spine().size() << "\n";
    } else {
        std::cout << "[SKIP] MOBIBook (no " << fix << "/sample.mobi)\n";
    }

    // 4. CHMBook
    if (dir_exists(fix + "/sample.chm")) {
        CHMBook cb;
        if (!cb.load(fix + "/sample.chm")) {
            std::cerr << "[FAIL] CHMBook load error: " << cb.get_error() << "\n";
            return 1;
        }
        assert(!cb.get_spine().empty());
        const std::string html = cb.get_string(cb.get_spine()[0].href);
        assert(html.find("CHM Format Test") != std::string::npos);
        assert(render::render_html_to_ppm(html, out + "/04_chm.ppm", 720, 480));
        std::cout << "[PASS] CHMBook: spine=" << cb.get_spine().size()
                  << " toc=" << cb.get_ocf_package().toc.size() << "\n";
    } else {
        std::cout << "[SKIP] CHMBook (no " << fix << "/sample.chm)\n";
    }

    // 5. CBRBook (RAR4 Store)
    if (dir_exists(fix + "/sample.cbr")) {
        CBRBook cbr;
        if (!cbr.load(fix + "/sample.cbr")) {
            std::cerr << "[FAIL] CBRBook load error: " << cbr.get_error() << "\n";
            return 1;
        }
        assert(cbr.is_paged());
        assert(cbr.get_spine().size() == 1);
        const std::string phtml = cbr.get_string(cbr.get_spine()[0].href);
        assert(phtml.find("#img=1") != std::string::npos);
        const auto png = cbr.get_binary("", "#img=1");
        assert(png.size() > 8 && png[0] == 0x89 && png[1] == 'P' && png[2] == 'N' && png[3] == 'G');
        std::ofstream pf(out + "/05_cbr_extracted.png", std::ios::binary);
        pf.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
        std::cout << "[PASS] CBRBook: spine=" << cbr.get_spine().size()
                  << " extracted_png_bytes=" << png.size() << "\n";
    } else {
        std::cout << "[SKIP] CBRBook (no " << fix << "/sample.cbr)\n";
    }

    // 6. DJVUBook
    if (dir_exists(fix + "/sample.djvu")) {
        DjVuBook djvu;
        if (!djvu.load(fix + "/sample.djvu")) {
            std::cerr << "[FAIL] DJVUBook load error: " << djvu.get_error() << "\n";
            return 1;
        }
        assert(djvu.is_paged());
        assert(djvu.get_spine().size() == 1);
        const std::string html = djvu.get_string(djvu.get_spine()[0].href);
        assert(!html.empty());
        {
            const auto png = djvu.get_binary("", "#page=1");
            std::ofstream pf(out + "/djvu_page1.png", std::ios::binary);
            pf.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
            std::ofstream hf(out + "/djvu_page1.html", std::ios::binary);
            hf << html;
            render::render_html_to_ppm(html, out + "/djvu_page1.ppm", 800, 1000);
            // A5 4a：注入 book provider，离屏走后端解码→合成→读回，隔离 Skia 合成层与
            // GUI 上屏通道；落盘 PNG 供像素复核（编码层 PNG 为 djvu_page1.png）。
            auto djvu_provider = [&](const std::string& url) {
                return djvu.get_binary("", url);
            };
            render::render_html_to_png(html, out + "/djvu_page1_offscreen.png", 800, 1000,
                                       djvu_provider);
            std::cout << "[PASS] DJVUBook: spine=" << djvu.get_spine().size()
                      << " version=" << djvu.get_version()
                      << " page1_png_bytes=" << png.size() << "\n";
        }
        // C 批划选接入：get_page_text_lines 查询接口。fixture 无 zone 数据时
        // 返回 false（保持既有空行为）；有 zone 时行矩形必须落在 [0,1] 且带文本。
        {
            std::vector<sel::PageTextLine> plines;
            const bool have = djvu.get_page_text_lines(0, plines);
            if (have) {
                assert(!plines.empty());
                for (const auto& l : plines) {
                    (void)l;   // NDEBUG 下 assert 被裁剪，保持变量被引用
                    assert(!l.text.empty());
                    assert(l.x >= 0.0f && l.x <= 1.0f && l.w >= 0.0f && l.x + l.w <= 1.0f + 1e-3f);
                    assert(l.y >= 0.0f && l.y <= 1.0f && l.h >= 0.0f && l.y + l.h <= 1.0f + 1e-3f);
                }
            }
            std::vector<sel::PageTextLine> oob;
            assert(!djvu.get_page_text_lines(-1, oob) && oob.empty());
            assert(!djvu.get_page_text_lines(99, oob) && oob.empty());
            std::cout << "[PASS] DJVUBook get_page_text_lines: zone=" << (have ? "yes" : "no")
                      << " lines=" << plines.size() << "\n";
        }
    } else {
        std::cout << "[SKIP] DJVUBook (no " << fix << "/sample.djvu)\n";
    }

    // 7. PDFBook（fixture 缺失或损坏都应优雅失败；有 pdfium 运行时且 fixture
    // 有效时允许加载成功——两种结果都不崩溃即可）
    {
        PDFBook pdf;
        bool ok = pdf.load(fix + "/sample.pdf");
        if (!ok) {
            std::cout << "[PASS] PDFBook: graceful fail (no fixture/pdfium), err=\""
                      << pdf.get_error() << "\"\n";
        } else {
            std::cout << "[PASS] PDFBook: loaded (pdfium runtime present)\n";
        }
    }

    // 8. Theme rendering comparison (Light / Sepia / Dark)
    const std::string sample_body =
        "<h1>Theme &amp; Typography Check</h1>"
        "<p>Reading ergonomics test: contrast, borders, lists, and wrapping.</p>"
        "<ul><li>Line height &amp; spacing</li><li>Border &amp; card fill</li><li>Theme palette accuracy</li></ul>";
    assert(render::render_html_to_ppm(wrap_theme_html(sample_body, theme::LIGHT, "LIGHT"),
                                      out + "/06_theme_light.ppm", 640, 360));
    assert(render::render_html_to_ppm(wrap_theme_html(sample_body, theme::SEPIA, "SEPIA"),
                                      out + "/07_theme_sepia.ppm", 640, 360));
    assert(render::render_html_to_ppm(wrap_theme_html(sample_body, theme::DARK, "DARK"),
                                      out + "/08_theme_dark.ppm", 640, 360));
    std::cout << "[PASS] Themes rendered (LIGHT, SEPIA, DARK)\n";

    // 9. BookFormatInfo 数据源断言（data/ 真实样本）
    // 注意：Release 构建带 NDEBUG，assert 被剥离；这里用显式失败计数保证断言真实生效。
    {
        namespace fs = std::filesystem;
        std::string td;
        auto pick_dir = [&](const std::string& p) {
            if (td.empty() && dir_exists(p)) td = p;
        };
        if (args.size() > 1) {
            std::string a = args[1];
            const std::string suffix = "/fixtures";
            if (a.size() > suffix.size() &&
                a.compare(a.size() - suffix.size(), suffix.size(), suffix) == 0)
                a = a.substr(0, a.size() - suffix.size());
            pick_dir(a);
        }
        if (const char* e = std::getenv("SR_TESTDATA_DIR")) pick_dir(e);
        pick_dir("data");
        pick_dir("../data");
        pick_dir("../../data");
        std::cout << "format_info testdata: " << (td.empty() ? "<none>" : td) << "\n";

        int fmt_fail = 0;
        auto req = [&](bool ok, const std::string& what) {
            if (!ok) { std::cerr << "[FAIL] " << what << "\n"; ++fmt_fail; }
            else std::cout << "  [ok] " << what << "\n";
        };
        auto has_feature = [](const BookFormatInfo& i, const char* key) {
            return std::find(i.features.begin(), i.features.end(), key) != i.features.end();
        };
        auto dump_info = [](const BookFormatInfo& i) {
            std::cout << "    format_info: name=" << i.format_name
                      << " version=" << (i.format_version.empty() ? "<empty>" : i.format_version)
                      << " features=[";
            for (size_t k = 0; k < i.features.size(); ++k) {
                if (k) std::cout << ",";
                std::cout << i.features[k];
            }
            std::cout << "] raw=[";
            for (const auto& kv : i.raw_info)
                std::cout << kv.first << "=" << kv.second << ";";
            std::cout << "]\n";
        };
        auto verify = [&](Book& b, const std::string& rel, const char* expect_name,
                          const std::string& expect_ver, const char* must_feature) -> bool {
            const std::string path = td + "/" + rel;
            if (!dir_exists(path)) {
                std::cout << "[SKIP] format_info " << rel << " (no fixture)\n";
                return false;
            }
            if (!b.load(path)) {
                std::cout << "[SKIP] format_info " << rel
                          << " (load failed: " << b.get_error() << ")\n";
                return false;
            }
            const BookFormatInfo fi = b.format_info();
            std::cout << "[INFO] " << rel << "\n";
            dump_info(fi);
            req(fi.format_name == expect_name,
                rel + ": format_name == " + std::string(expect_name));
            if (!expect_ver.empty())
                req(fi.format_version == expect_ver,
                    rel + ": format_version == " + expect_ver);
            if (must_feature)
                req(has_feature(fi, must_feature),
                    rel + ": has feature " + std::string(must_feature));
            req(!fi.raw_info.empty(), rel + ": raw_info non-empty");
            return true;
        };

        if (!td.empty()) {
            // verify 返回 load 成败：未成功 load 的实例交给 check_page_semantics 走空态分支。
            TextBook t2;          const bool t2_ok  = verify(t2,  "7z_i.txt",   "TXT",      "",     bookfmt::kTextLayer);
            MarkdownBook md;      const bool md_ok  = verify(md,  "test.md",    "Markdown", "",     bookfmt::kGfm);
            HtmlBook h2;          const bool h2_ok  = verify(h2,  "test-debt-s1.html", "HTML", "",  bookfmt::kTextLayer);
            EPUBBook e3;          const bool e3_ok  = verify(e3,  "p3b_probe.epub", "EPUB", "v3",   bookfmt::kReflow);
            EPUBBook e2;          verify(e2,  "_t1.epub",   "EPUB",     "v2",   bookfmt::kReflow);
            mobi::MobiBook m7;    const bool m7_ok  = verify(m7,  "Li Xiang Guo  (Shang Wu Yi Yi S - Bai La Tu  (Plato).mobi",
                                         "MOBI", "v7", bookfmt::kTextLayer);
            // 负例：非 DRM 书不得误报 encryption（MOBI 头 DRM 字段为 0xFFFFFFFF 哨兵）。
            // 未 load 时 format_info 返回空信息，此断言同样成立，兼作空态不崩检查。
            req(!has_feature(m7.format_info(), bookfmt::kEncryption),
                "MOBI v7 sample: no encryption false positive");
            mobi::MobiBook kf8;   verify(kf8, "p3_probe2.azw3", "MOBI", "v8",   bookfmt::kTextLayer);
            DjVuBook dj;          const bool dj_ok  = verify(dj,  "test.djvu",  "DjVu",     "v2.0", bookfmt::kPaged);
            std::string chm_file;
            for (const auto& ent : fs::directory_iterator(td)) {
                if (ent.path().extension() == ".chm") {
                    chm_file = ent.path().filename().string();
                    break;
                }
            }
            if (!chm_file.empty()) {
                CHMBook ch;
                verify(ch, chm_file, "CHM", "v3", bookfmt::kCompression);
            } else {
                std::cout << "[SKIP] format_info CHM (no .chm sample)\n";
            }
            CBRBook cbr;          const bool cbr_ok = verify(cbr, "bobby_make_believe_sample.cbr", "CBR", "v5", bookfmt::kPaged);
            CBZBook cbz;          const bool cbz_ok = verify(cbz, "Tintin - 01 - Tintin au Pays des Soviets (Ver.cbz",
                                         "CBZ", "", bookfmt::kPaged);
            PDFBook pdf2;         verify(pdf2, "sample1.pdf", "PDF", "v1.6", bookfmt::kPaged);

            // 页码语义诊断（只读核对 HostContract.cpp:177 current_page_number /
            // HostContract.cpp:2170 pageTotal / NavSelection.cpp:543 pg_page_count 的调用前提）。
            // 页族书（DjVu/CBR/CBZ/PDF）spine 一项=一页，Single 几何下可用 spine.size()
            // 当页总数；流式书（TXT/HTML/MD/EPUB/MOBI）spine 是章节，不是页。
            auto check_page_semantics = [&](Book& b, bool want_paged, const char* tag) {
                req(b.is_paged() == want_paged,
                    std::string(tag) + ": is_paged() == " + (want_paged ? "true" : "false"));
                req(!b.get_spine().empty(), std::string(tag) + ": spine non-empty");
            };
            check_page_semantics(t2,  false, "TXT");
            check_page_semantics(md,  false, "Markdown");
            check_page_semantics(h2,  false, "HTML");
            check_page_semantics(e3,  false, "EPUB");
            check_page_semantics(m7,  false, "MOBI");
            check_page_semantics(dj,  true,  "DjVu");
            check_page_semantics(cbr, true,  "CBR");
            check_page_semantics(cbz, true,  "CBZ");
            // PDF 依 pdfium 运行期可得性决定 load 成败，此处不做环境相关的 spine 断言。
            // pgmath 不变量：page_count 恒 ≥1，page_for 钳到 [0,count-1]；
            // 说明 HostContract 的页码分式不会出现 0 作分母，但分母只反映当前章文档高。
            req(pgmath::page_count(100.0f, 100.0f) == 1, "pgmath page_count exact");
            req(pgmath::page_count(150.0f, 100.0f) == 2, "pgmath page_count ceil");
            req(pgmath::page_count(0.0f, 100.0f) == 1,   "pgmath page_count min=1");
            req(pgmath::page_for(0.0f, 100.0f, 150.0f, 2) == 0,  "pgmath page_for first");
            req(pgmath::page_for(199.0f, 100.0f, 150.0f, 2) == 1,"pgmath page_for clamp last");
            req(pgmath::page_for(999.0f, 100.0f, 150.0f, 2) == 1,"pgmath page_for overflow clamp");
            req(pgmath::page_step(0, 1, 3) == 1 && pgmath::page_step(0, -1, 3) == 0,
                "pgmath page_step clamps");
        } else {
            std::cout << "[SKIP] format_info: no data dir found\n";
        }
        if (fmt_fail) {
            std::cerr << "[FAIL] BookFormatInfo checks: " << fmt_fail << " failure(s)\n";
            return 1;
        }
        std::cout << "[PASS] BookFormatInfo data-source checks\n";
    }

    // ---------------- EPUB 修复批次：无需 fixture 的工具级断言 ----------------
    // docs/epub-load-diagnosis-2026-12-03.md：P0-1 前缀局部名、P0-2 SVG data URI
    // 内联、format_info 空态防护。合成字符串直接测工具，不依赖书库。
    {
        int fix_fail = 0;
        auto fx = [&](bool ok, const char* what) {
            if (!ok) { std::cerr << "[FAIL] " << what << "\n"; ++fix_fail; }
        };

        fx(epubfix::xml_local_name("opf:manifest") == "manifest", "xml_local_name strips opf:");
        fx(epubfix::xml_local_name("ncx:navPoint") == "navPoint", "xml_local_name strips ncx:");
        fx(epubfix::xml_local_name("manifest") == "manifest", "xml_local_name keeps plain name");
        fx(epubfix::xml_local_name(nullptr).empty(), "xml_local_name nullptr safe");

        const std::string html =
            "<p>plain-text-untouched</p>"
            "<svg viewBox=\"0 0 10 10\"><image xlink:href=\"cover.jpeg\" href='c.png'/></svg>"
            "<svg><image xlink:href=\"http://host/a.png\" href=\"data:image/png;base64,AAAA\"/></svg>"
            "<svg><image xlink:href=\"missing.png\"/></svg>";
        const std::string svgOut = srmath::inline_svg_external_images(
            html, [](const std::string& href, std::vector<uint8_t>& bytes) {
                if (href == "cover.jpeg") { bytes = {0xFF, 0xD8, 0xFF, 0xE0}; return true; }
                if (href == "c.png")      { bytes = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A}; return true; }
                return false;   // http/data 由工具跳过；missing 取图失败
            });
        fx(svgOut.find("plain-text-untouched") != std::string::npos,
           "SVG inline: non-SVG block untouched");
        fx(svgOut.find("data:image/jpeg;base64,") != std::string::npos,
           "SVG inline: relative href -> data URI (mime sniffed from JPEG magic)");
        fx(svgOut.find("data:image/png;base64,") != std::string::npos,
           "SVG inline: href='...' single quote resolved");
        fx(svgOut.find("xlink:href=\"http://host/a.png\"") != std::string::npos,
           "SVG inline: absolute http URL skipped");
        fx(svgOut.find("data:image/png;base64,AAAA") != std::string::npos,
           "SVG inline: existing data URI preserved");
        fx(svgOut.find("xlink:href=\"missing.png\"") != std::string::npos,
           "SVG inline: missing image keeps original href (no crash)");

        const std::string mixed =
            "<img src=\"cover.jpeg\"/><svg><image href=\"cover.jpeg\"/></svg>";
        const std::string mixedOut = srmath::inline_svg_external_images(
            mixed, [](const std::string&, std::vector<uint8_t>& bytes) {
                bytes = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A}; return true;
            });
        fx(mixedOut.find("<img src=\"cover.jpeg\"/>") != std::string::npos,
           "SVG inline: <img> outside SVG untouched");
        fx(mixedOut.find("<svg><image href=\"data:image/png;base64,") != std::string::npos,
           "SVG inline: <image> inside SVG inlined");

        EPUBBook emptyBook;
        const BookFormatInfo efi = emptyBook.format_info();
        fx(efi.format_name == "EPUB" && efi.features.empty() && efi.raw_info.empty(),
           "EPUB format_info on unloaded book returns safe empty info");

        if (fix_fail) {
            std::cerr << "[FAIL] EPUB fix batch: " << fix_fail << " failure(s)\n";
            return 1;
        }
        std::cout << "[PASS] EPUB fix batch (xml_local_name / SVG data URI / empty format_info)\n";
    }

    // ---------------- SIMP-110：书籍特性数据层（合成夹具，全内存） ----------------
    {
        int f110 = 0;
        auto need = [&](bool ok, const char* what) {
            if (!ok) { std::cerr << "[FAIL][SIMP-110] " << what << "\n"; ++f110; }
        };
        auto has_f = [](const BookFormatInfo& i, const char* k) {
            return std::find(i.features.begin(), i.features.end(), k) != i.features.end();
        };

        // PDF：文本层按实际提取结果判定 + get_plain_text 接通 + 元数据不靠文件名回退
        {
            PDFBook blank;
            const std::string blankPdf = simp110::build_pdf(false);
            const bool okB = blank.load(bookio::Source::from_memory(blankPdf, "blank.pdf"));
            need(okB, "blank PDF fixture loads");
            if (!okB) std::cerr << "  blank PDF err: " << blank.last_error() << "\n";
            if (okB) {
                const BookFormatInfo fi = blank.format_info();
                need(!has_f(fi, bookfmt::kTextLayer), "blank PDF: kTextLayer absent");
                need(!blank.supports_text_search(), "blank PDF: supports_text_search false");
                need(blank.get_plain_text(0).empty(), "blank PDF: get_plain_text empty");
                need(!has_f(fi, bookfmt::kMetadata), "blank PDF: kMetadata absent (filename fallback excluded)");
            }
            PDFBook textPdf;
            const std::string textPdfBytes = simp110::build_pdf(true);
            const bool okT = textPdf.load(bookio::Source::from_memory(textPdfBytes, "text.pdf"));
            need(okT, "text PDF fixture loads");
            if (!okT) std::cerr << "  text PDF err: " << textPdf.last_error() << "\n";
            if (okT) {
                const BookFormatInfo fi = textPdf.format_info();
                need(has_f(fi, bookfmt::kTextLayer), "text PDF: kTextLayer present");
                need(textPdf.supports_text_search(), "text PDF: supports_text_search true");
                need(textPdf.get_plain_text(0).find("Hello") != std::string::npos,
                     "text PDF: get_plain_text contains Hello");
            }
        }

        // MOBI：EXTH 201 是 0 基封面偏移（应为 +1）；无真实 INDX 不报 outline；kMetadata 看 EXTH
        {
            mobi::MobiBook m;
            const auto bytes = simp110::build_mobi(true, 1);
            const bool ok = m.load(bookio::Source::from_memory(bytes, "t.mobi"));
            need(ok, "MOBI synthetic fixture loads");
            if (ok) {
                const BookFormatInfo fi = m.format_info();
                need(has_f(fi, bookfmt::kTextLayer), "MOBI: kTextLayer");
                need(has_f(fi, bookfmt::kMetadata), "MOBI: kMetadata from EXTH");
                need(!has_f(fi, bookfmt::kOutline), "MOBI: no kOutline without real INDX toc");
                need(!has_f(fi, bookfmt::kTocHierarchy), "MOBI: no kTocHierarchy without real INDX");
                need(!has_f(fi, bookfmt::kEncryption), "MOBI: no kEncryption dead branch");
                need(has_f(fi, bookfmt::kCover), "MOBI: kCover from EXTH 201 mapping");
                const std::vector<uint8_t> expect = {0x89,'P','N','G',0x0D,0x0A,0x1A,0x0A,'2'};
                need(m.get_cover() == expect, "MOBI EXTH201=1 selects second image (recindex 2)");
            }
            mobi::MobiBook m2;
            const auto bytes2 = simp110::build_mobi(false, 0);
            const bool ok2 = m2.load(bookio::Source::from_memory(bytes2, "t2.mobi"));
            need(ok2, "MOBI no-EXTH fixture loads");
            if (ok2) {
                const BookFormatInfo fi = m2.format_info();
                need(!has_f(fi, bookfmt::kMetadata), "MOBI no EXTH: kMetadata absent");
                need(!has_f(fi, bookfmt::kCover), "MOBI no EXTH: kCover absent");
            }
        }

        // EPUB：字体混淆不算 DRM 且能还原字体；正文加密仍拒绝
        {
            const std::string idpfAlg = "http://www.idpf.org/2008/embedding";
            const std::string aesAlg  = "http://www.w3.org/2001/04/xmlenc#aes128-ctr";

            EPUBBook e;
            const auto plainBytes = simp110::build_epub("", false);
            const bool okP = e.load(bookio::Source::from_memory(plainBytes, "plain.epub"));
            need(okP, "EPUB plain fixture loads");
            if (!okP) std::cerr << "  EPUB plain err: " << e.get_error() << "\n";
            if (okP) {
                const BookFormatInfo fi = e.format_info();
                need(!has_f(fi, bookfmt::kEncryption), "EPUB plain: no kEncryption");
                need(has_f(fi, bookfmt::kMetadata), "EPUB plain: kMetadata");
            }

            EPUBBook ef;
            const auto obfBytes = simp110::build_epub(
                simp110::epub_enc_xml("OEBPS/font.ttf", idpfAlg), true);
            const bool okF = ef.load(bookio::Source::from_memory(obfBytes, "obf.epub"));
            need(okF, "EPUB obfuscated-font fixture loads");
            if (!okF) std::cerr << "  EPUB obf err: " << ef.get_error() << "\n";
            if (okF) {
                need(!has_f(ef.format_info(), bookfmt::kEncryption),
                     "EPUB font obfuscation: not reported as encryption");
                const auto font = ef.get_binary("OEBPS/chapter.xhtml", "font.ttf");
                const auto expectPlain = simp110::build_font_plain();
                if (font != expectPlain) {
                    std::cerr << "  font size=" << font.size()
                              << " first=" << (font.empty() ? -1 : int(font[0]))
                              << (font.size() > 1 ? int(font[1]) : -1)
                              << (font.size() > 2 ? int(font[2]) : -1)
                              << (font.size() > 3 ? int(font[3]) : -1)
                              << " expect size=" << expectPlain.size() << "\n";
                }
                need(font == expectPlain,
                     "EPUB IDPF font obfuscation restored to plain bytes");
            }

            EPUBBook ex;
            const auto xBytes = simp110::build_epub(
                simp110::epub_enc_xml("OEBPS/pic.jpg", aesAlg), false);
            const bool okX = ex.load(bookio::Source::from_memory(xBytes, "x.epub"));
            need(okX, "EPUB non-spine AES fixture loads");
            if (!okX) std::cerr << "  EPUB x err: " << ex.get_error() << "\n";
            if (okX) need(!has_f(ex.format_info(), bookfmt::kEncryption),
                          "EPUB non-spine AES resource: not kEncryption");

            EPUBBook ec;
            const auto cBytes = simp110::build_epub(
                simp110::epub_enc_xml("OEBPS/chapter.xhtml", aesAlg), false);
            const bool okC = ec.load(bookio::Source::from_memory(cBytes, "c.epub"));
            need(!okC && ec.load_error_kind() == LoadErrorKind::Encrypted,
                 "EPUB spine AES rejected as Encrypted");
        }

        // HTML / Markdown：encoding_detect 与 toc_hierarchy 上报
        {
            const std::string bigHtml =
                "<html><head><title>Meta Title</title></head><body><h1>Top</h1><p>" +
                std::string(40000, 'a') + "</p><h2>Sub</h2><p>tail</p></body></html>";
            HtmlBook h;
            const bool okH = h.load(bookio::Source::from_memory(bigHtml, "big.html"));
            need(okH, "HTML big fixture loads");
            if (okH) {
                const BookFormatInfo fi = h.format_info();
                need(has_f(fi, bookfmt::kEncodingDetect), "HTML: kEncodingDetect");
                need(has_f(fi, bookfmt::kTocHierarchy), "HTML: kTocHierarchy from h1/h2");
                need(has_f(fi, bookfmt::kMetadata), "HTML: kMetadata with <title>");
            }
            HtmlBook hnt;
            const std::string noTitleHtml = "<html><body><p>no title</p></body></html>";
            const bool okH2 = hnt.load(bookio::Source::from_memory(noTitleHtml, "nt.html"));
            need(okH2, "HTML no-title fixture loads");
            if (okH2) need(!has_f(hnt.format_info(), bookfmt::kMetadata),
                           "HTML without <title>: kMetadata absent");

            const std::string md =
                "# Top\n\n" + std::string(40000, 'b') + "\n\n## Sub\n\ntail\n";
            MarkdownBook mb;
            const bool okM = mb.load(bookio::Source::from_memory(md, "big.md"));
            need(okM, "Markdown big fixture loads");
            if (okM) {
                const BookFormatInfo fi = mb.format_info();
                need(has_f(fi, bookfmt::kEncodingDetect), "Markdown: kEncodingDetect");
                need(has_f(fi, bookfmt::kTocHierarchy), "Markdown: kTocHierarchy");
                need(has_f(fi, bookfmt::kGfm), "Markdown: kGfm");
            }
        }

        // CBZ：ZIP 加密位检测
        {
            std::vector<simp110::ZipEntry> es;
            es.push_back({"p1.png", {0x89,'P','N','G',0x0D,0x0A,0x1A,0x0A,'1'}, 0});
            es.push_back({"p2.png", {0x89,'P','N','G',0x0D,0x0A,0x1A,0x0A,'2'}, 0x0001});
            CBZBook cbz;
            const bool okE = cbz.load(bookio::Source::from_memory(simp110::build_zip(es), "enc.cbz"));
            need(okE, "CBZ encrypted-flag fixture loads");
            if (!okE) std::cerr << "  CBZ err: " << cbz.get_error() << "\n";
            if (okE) need(has_f(cbz.format_info(), bookfmt::kEncryption),
                          "CBZ: encrypted entry flagged");
            std::vector<simp110::ZipEntry> es2;
            es2.push_back({"p1.png", {0x89,'P','N','G',0x0D,0x0A,0x1A,0x0A,'1'}, 0});
            CBZBook cbz2;
            const bool okC = cbz2.load(bookio::Source::from_memory(simp110::build_zip(es2), "plain.cbz"));
            need(okC, "CBZ plain fixture loads");
            if (!okC) std::cerr << "  CBZ plain err: " << cbz2.get_error() << "\n";
            if (okC) need(!has_f(cbz2.format_info(), bookfmt::kEncryption),
                          "CBZ plain: no kEncryption");
        }

        // format_info 缓存：60 次刷新只构造一次
        {
            struct CountingHtml : HtmlBook {
                mutable int calls = 0;
                BookFormatInfo format_info() const override {
                    ++calls;
                    return HtmlBook::format_info();
                }
            };
            CountingHtml cb;
            const bool ok = cb.load(bookio::Source::from_memory(
                std::string("<html><body><p>x</p></body></html>"), "c.html"));
            need(ok, "cache probe fixture loads");
            if (ok) {
                BookFormatInfoCache cache;
                for (int i = 0; i < 60; ++i) (void)cache.get(cb);
                need(cb.calls == 1, "format_info constructed once across 60 refreshes");
                need(cache.get(cb).format_name == "HTML", "cache returns HTML info");
            }
        }

        if (f110) {
            std::cerr << "[FAIL] SIMP-110 data-layer checks: " << f110 << " failure(s)\n";
            return 1;
        }
        std::cout << "[PASS] SIMP-110 data-layer checks (PDF/MOBI/EPUB/HTML/MD/CBZ/cache)\n";
    }

    if (!sr_test::cleanup_temp("formats_and_render", "test_formats_and_render")) {
        std::cerr << "[FAIL] temp artifacts not cleaned\n";
        return 1;
    }
    return 0;
}
