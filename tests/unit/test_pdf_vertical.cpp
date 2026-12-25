// test_pdf_vertical —— M5：竖排文本、多栏行序、预定义 CJK CMap（UniGB/UniJIS/UniCNS/UniKS）。
#include "../../src/Book/PDFDocument.h"
#include "pdf_fixture.h"

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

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

class MemSource : public pdfdoc::PDFSource {
 public:
    explicit MemSource(std::string bytes) : bytes_(std::move(bytes)) {}
    uint64_t size() const override { return bytes_.size(); }
    bool read_at(uint64_t off, void* out, size_t n) const override {
        if (off > bytes_.size() || n > bytes_.size() - off) return false;
        std::memcpy(out, bytes_.data() + off, n);
        return true;
    }
    std::string bytes_;
};

std::string widths_600_26() {
    std::string s = "[";
    for (int i = 0; i < 26; ++i) {
        if (i) s += ' ';
        s += "600";
    }
    s += "]";
    return s;
}

std::string build_simple_doc(const std::string& content) {
    pdf_fixture::Writer w;
    const int catalog = w.add("<< /Type /Catalog /Pages 2 0 R >>");
    w.add("<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 300 300] >>");
    w.add("<< /Type /Page /Parent 2 0 R /Resources << /Font << /F1 4 0 R >> >> /Contents 5 0 R >>");
    w.add("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /FirstChar 65 /LastChar 90 /Widths " +
          widths_600_26() + " /ToUnicode 6 0 R >>");
    w.add_stream("", content);
    const std::string tu =
        "/CIDInit /ProcSet findresource begin\n12 dict begin\nbegincmap\n"
        "1 begincodespacerange\n<00> <FF>\nendcodespacerange\n"
        "7 beginbfchar\n<44> <0044>\n<45> <0045>\n<48> <0048>\n<4C> <004C>\n"
        "<4F> <004F>\n<52> <0052>\n<57> <0057>\nendbfchar\n"
        "endcmap\nend\nend\n";
    w.add_stream("", tu);
    w.set_root(catalog);
    return w.build();
}

// CJK Type0 文档：encoding 为字体 /Encoding（Identity-H / Identity-V / UniGB-UCS2-H / UniJIS-UTF16-H…）
std::string build_cjk_doc(const std::string& content, const std::string& encoding, bool with_tounicode) {
    pdf_fixture::Writer w;
    const int catalog = w.add("<< /Type /Catalog /Pages 2 0 R >>");
    w.add("<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 300 300] >>");
    w.add("<< /Type /Page /Parent 2 0 R /Resources << /Font << /F1 4 0 R >> >> /Contents 5 0 R >>");
    w.add("<< /Type /Font /Subtype /Type0 /BaseFont /SimSun /Encoding /" + encoding +
          (with_tounicode ? " /DescendantFonts [7 0 R] /ToUnicode 6 0 R >>"
                          : " /DescendantFonts [7 0 R] >>"));
    w.add_stream("", content);
    if (with_tounicode) {
        const std::string tu =
            "/CIDInit /ProcSet findresource begin\n12 dict begin\nbegincmap\n"
            "1 begincodespacerange\n<0000> <FFFF>\nendcodespacerange\n"
            "5 beginbfchar\n<4F60> <4F60>\n<597D> <597D>\n<FF0C> <FF0C>\n<4E16> <4E16>\n<754C> <754C>\n"
            "endbfchar\nendcmap\nend\nend\n";
        w.add_stream("", tu);
    } else {
        w.add("null");
    }
    w.add("<< /Type /Font /Subtype /CIDFontType2 /BaseFont /SimSun "
          "/CIDSystemInfo << /Registry (Adobe) /Ordering (Japan1) /Supplement 4 >> /DW 1000 >>");
    w.set_root(catalog);
    return w.build();
}

std::shared_ptr<pdfdoc::PDFDocument> open_pdf(const std::string& bytes) {
    return pdfdoc::PDFDocument::open(std::make_shared<MemSource>(bytes), pdfdoc::PDFOptions{});
}

bool has_line(const std::vector<pdfdoc::PDFTextLine>& lines, const std::string& text) {
    for (const auto& l : lines)
        if (l.text == text) return true;
    return false;
}

void test_multicolumn() {
    const std::string content =
        "BT /F1 12 Tf 20 250 Td (HELLO) Tj 0 -20 Td (WORLD) Tj ET "
        "BT /F1 12 Tf 170 250 Td (HELLO) Tj 0 -20 Td (WORLD) Tj ET";
    auto doc = open_pdf(build_simple_doc(content));
    check(doc && doc->page_count() == 1, "columns: opened");
    std::vector<pdfdoc::PDFTextLine> lines;
    check(doc->page_text_lines(0, lines), "columns: lines available");
    check(lines.size() == 4, "columns: 4 lines");
    if (lines.size() == 4) {
        check(lines[0].text == "HELLO" && lines[1].text == "WORLD", "columns: left column first");
        check(lines[2].text == "HELLO" && lines[3].text == "WORLD", "columns: right column second");
        check(lines[0].x < 0.5f && lines[2].x > 0.5f, "columns: left lines have smaller x");
        check(lines[0].y < lines[1].y, "columns: top-to-bottom within column");
    }
    const std::string text = doc->page_text(0);
    check(text.find("HELLO\nWORLD\nHELLO\nWORLD") == 0, "columns: page_text order");
}

void test_vertical() {
    // 两列竖排：右列 "你好"，左列 "世界"
    const std::string content =
        "BT /F1 12 Tf 1 0 0 1 200 250 Tm <4F60597D> Tj ET "
        "BT /F1 12 Tf 1 0 0 1 140 250 Tm <4E16754C> Tj ET";
    auto doc = open_pdf(build_cjk_doc(content, "Identity-V", true));
    check(doc && doc->page_count() == 1, "vertical: opened");
    std::vector<pdfdoc::PDFTextLine> lines;
    check(doc->page_text_lines(0, lines), "vertical: lines available");
    check(lines.size() == 2, "vertical: two columns");
    if (lines.size() == 2) {
        check(lines[0].text == "\xE4\xBD\xA0\xE5\xA5\xBD", "vertical: right column first (你好)");
        check(lines[1].text == "\xE4\xB8\x96\xE7\x95\x8C", "vertical: left column second (世界)");
        check(lines[0].x > lines[1].x, "vertical: right column has larger x");
        check(lines[0].w > 0.f && lines[0].h > 0.f, "vertical: positive box");
        check(lines[0].x >= 0.f && lines[0].y >= 0.f && lines[0].x + lines[0].w <= 1.01f &&
                  lines[0].y + lines[0].h <= 1.01f,
              "vertical: normalized box in range");
    }
    check(doc->page_text(0) == "\xE4\xBD\xA0\xE5\xA5\xBD\n\xE4\xB8\x96\xE7\x95\x8C",
          "vertical: page_text columns separated by LF");
}

void test_predefined_cmaps() {
    // UniGB-UCS2-H：码即 UCS-2（无 ToUnicode 也能出中文）
    {
        auto doc = open_pdf(build_cjk_doc("BT /F1 12 Tf 10 100 Td <4F60597D> Tj ET", "UniGB-UCS2-H", false));
        check(doc && doc->page_count() == 1, "cmap UniGB-UCS2-H: opened");
        check(doc->page_text(0) == "\xE4\xBD\xA0\xE5\xA5\xBD", "cmap UniGB-UCS2-H: 你好");
    }
    // UniJIS-UTF16-H：代理对 → U+20000
    {
        auto doc = open_pdf(build_cjk_doc("BT /F1 12 Tf 10 100 Td <D840DC00> Tj ET", "UniJIS-UTF16-H", false));
        check(doc && doc->page_count() == 1, "cmap UniJIS-UTF16-H: opened");
        check(doc->page_text(0) == "\xF0\xA0\x80\x80", "cmap UniJIS-UTF16-H: surrogate pair U+20000");
    }
    // UniCNS-UCS2-V / UniKS-UCS2-H 也走预定义识别
    {
        auto doc = open_pdf(build_cjk_doc("BT /F1 12 Tf 10 100 Td <4E16> Tj ET", "UniCNS-UCS2-V", false));
        check(doc && doc->page_count() == 1, "cmap UniCNS-UCS2-V: opened");
        check(doc->page_text(0) == "\xE4\xB8\x96", "cmap UniCNS-UCS2-V: 世");
    }
    {
        auto doc = open_pdf(build_cjk_doc("BT /F1 12 Tf 10 100 Td <754C> Tj ET", "UniKS-UCS2-H", false));
        check(doc && doc->page_count() == 1, "cmap UniKS-UCS2-H: opened");
        check(doc->page_text(0) == "\xE7\x95\x8C", "cmap UniKS-UCS2-H: 界");
    }
}

}  // namespace

int main() {
    test_multicolumn();
    test_vertical();
    test_predefined_cmaps();
    std::printf("pdf_vertical: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
