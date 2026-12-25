// test_pdf_text —— pdfdoc 库 M3：内容流解释 → 文本层（page_text / page_text_lines / 缓存/计数）。
//
// 夹具在测试内字节级拼装（C13）；判据为文本/数值/计数（C30）。
#include "../../src/Book/PDFDocument.h"
#include "../../src/Book/PDFDisplayList.h"
#include "pdf_fixture.h"

#include <cmath>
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

bool near(double a, double b, double tol = 1e-3) { return std::fabs(a - b) <= tol; }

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

std::shared_ptr<pdfdoc::PDFDocument> open_pdf(const std::string& bytes) {
    return pdfdoc::PDFDocument::open(std::make_shared<MemSource>(bytes), pdfdoc::PDFOptions{});
}

std::string widths_600_26() {
    std::string s = "[";
    for (int i = 0; i < 26; ++i) {
        if (i) s += ' ';
        s += "600";
    }
    s += "]";
    return s;
}

// 简单 Type1 字体（Helvetica）+ ToUnicode（H/E/L/O/D/R/W）
std::string build_simple_doc(const std::string& content) {
    pdf_fixture::Writer w;
    const int catalog = w.add("<< /Type /Catalog /Pages 2 0 R >>");                          // 1
    w.add("<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 612 792] >>");                // 2
    w.add("<< /Type /Page /Parent 2 0 R /Resources << /Font << /F1 4 0 R >> >> /Contents 5 0 R >>");  // 3
    w.add("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /FirstChar 65 /LastChar 90 /Widths " +
          widths_600_26() + " /ToUnicode 6 0 R >>");                                           // 4
    w.add_stream("", content);                                                                 // 5
    const std::string tu =
        "/CIDInit /ProcSet findresource begin\n"
        "12 dict begin\n"
        "begincmap\n"
        "1 begincodespacerange\n<00> <FF>\nendcodespacerange\n"
        "7 beginbfchar\n"
        "<44> <0044>\n<45> <0045>\n<48> <0048>\n<4C> <004C>\n<4F> <004F>\n<52> <0052>\n<57> <0057>\n"
        "endbfchar\n"
        "endcmap\nend\nend\n";
    w.add_stream("", tu);                                                                      // 6
    w.set_root(catalog);
    return w.build();
}

// Type0 / Identity-H 字体（"你好，世界"）
std::string build_cjk_doc(const std::string& content) {
    pdf_fixture::Writer w;
    const int catalog = w.add("<< /Type /Catalog /Pages 2 0 R >>");                          // 1
    w.add("<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 612 792] >>");                // 2
    w.add("<< /Type /Page /Parent 2 0 R /Resources << /Font << /F1 4 0 R >> >> /Contents 5 0 R >>");  // 3
    w.add("<< /Type /Font /Subtype /Type0 /BaseFont /SimSun /Encoding /Identity-H "
          "/DescendantFonts [7 0 R] /ToUnicode 6 0 R >>");                                    // 4
    w.add_stream("", content);                                                                 // 5
    const std::string tu =
        "/CIDInit /ProcSet findresource begin\n"
        "12 dict begin\n"
        "begincmap\n"
        "1 begincodespacerange\n<0000> <FFFF>\nendcodespacerange\n"
        "5 beginbfchar\n"
        "<4F60> <4F60>\n<597D> <597D>\n<FF0C> <FF0C>\n<4E16> <4E16>\n<754C> <754C>\n"
        "endbfchar\n"
        "endcmap\nend\nend\n";
    w.add_stream("", tu);                                                                      // 6
    w.add("<< /Type /Font /Subtype /CIDFontType2 /BaseFont /SimSun "
          "/CIDSystemInfo << /Registry (Adobe) /Ordering (Identity) /Supplement 0 >> /DW 1000 >>");  // 7
    w.set_root(catalog);
    return w.build();
}

}  // namespace

int main() {
    // ---- 1. 基本文本 + 行框几何 ----
    {
        auto doc = open_pdf(build_simple_doc("BT /F1 24 Tf 72 720 Td (HELLO) Tj ET"));
        check(doc != nullptr, "simple doc opens");
        if (doc) {
            check(doc->page_text(0) == "HELLO", "page_text = HELLO");
            std::vector<pdfdoc::PDFTextLine> lines;
            check(doc->page_text_lines(0, lines), "page_text_lines ok");
            check(lines.size() == 1, "one text line");
            if (lines.size() == 1) {
                check(lines[0].text == "HELLO", "line text HELLO");
                check(lines[0].words.size() == 1 && lines[0].words[0].text == "HELLO", "one word HELLO");
                check(near(lines[0].x, 72.0 / 612.0), "line x = 72/612");
                check(near(lines[0].w, 72.0 / 612.0), "line w = 5*14.4/612 (widths 600)");
                check(near(lines[0].y, 1.0 - 738.0 / 792.0, 2e-3), "line y top = 1 - 738/792");
                check(near(lines[0].h, 24.0 / 792.0, 2e-3), "line h = 24/792");
            }
            // 重复访问命中显示列表缓存：解释次数不增
            (void)doc->page_text(0);
            (void)doc->page_text(0);
            check(doc->stats().content_interprets == 1, "display list cached (content_interprets == 1)");
        }
    }

    // ---- 2. TJ 字距 ----
    {
        auto doc = open_pdf(build_simple_doc("BT /F1 24 Tf 72 720 Td (HELLO) Tj ET"));
        auto doc2 = open_pdf(build_simple_doc("BT /F1 24 Tf 72 720 Td [(HE) -100 (LLO)] TJ ET"));
        check(doc && doc2, "TJ docs open");
        if (doc && doc2) {
            check(doc2->page_text(0) == "HELLO", "TJ text still HELLO");
            std::vector<pdfdoc::PDFTextLine> l1, l2;
            doc->page_text_lines(0, l1);
            doc2->page_text_lines(0, l2);
            check(l1.size() == 1 && l2.size() == 1, "TJ line counts");
            if (l1.size() == 1 && l2.size() == 1) {
                const double dw = l2[0].w - l1[0].w;
                check(near(dw, (100.0 / 1000.0 * 24.0) / 612.0, 2e-3), "TJ -100 adds 2.4pt of advance");
            }
        }
    }

    // ---- 3. Tr=3 不可见文字仍被抽出 ----
    {
        auto doc = open_pdf(build_simple_doc("BT /F1 12 Tf 3 Tr 72 700 Td (HELLO) Tj ET"));
        check(doc != nullptr && doc->page_text(0) == "HELLO", "invisible (Tr 3) text is extracted");
    }

    // ---- 4. 多行 + 阅读顺序（自上而下） ----
    {
        auto doc = open_pdf(build_simple_doc("BT /F1 12 Tf 72 700 Td (HELLO) Tj 0 -20 Td (WORLD) Tj ET"));
        check(doc != nullptr && doc->page_text(0) == "HELLO\nWORLD", "two lines in top-to-bottom order");
    }

    // ---- 5. Type0 / Identity-H + ToUnicode（CJK） ----
    {
        auto doc = open_pdf(build_cjk_doc("BT /F1 24 Tf 72 720 Td <4F60597DFF0C4E16754C> Tj ET"));
        check(doc != nullptr, "cjk doc opens");
        if (doc) {
            const std::string t = doc->page_text(0);
            check(t == "\xE4\xBD\xA0\xE5\xA5\xBD\xEF\xBC\x8C\xE4\xB8\x96\xE7\x95\x8C",
                  "Type0 Identity-H ToUnicode -> 你好，世界");
            std::vector<pdfdoc::PDFTextLine> lines;
            check(doc->page_text_lines(0, lines) && lines.size() == 1, "cjk one line");
            if (lines.size() == 1) {
                // DW 1000: 5 glyphs * 24pt = 120pt wide
                check(near(lines[0].x, 72.0 / 612.0) && near(lines[0].w, 120.0 / 612.0, 2e-3),
                      "cjk line geometry from DW=1000");
            }
        }
    }

    // ---- 6. Tc / Tw / Tz / Ts 的基本位移 ----
    {
        // Tc 5: 2 glyphs 600/1000*12=7.2 + 5 => width 2*7.2 + 2*5? (Tc applies after each glyph)
        auto doc = open_pdf(build_simple_doc("BT /F1 12 Tf 5 Tc 72 720 Td (HE) Tj ET"));
        check(doc != nullptr, "Tc doc opens");
        if (doc) {
            std::vector<pdfdoc::PDFTextLine> lines;
            doc->page_text_lines(0, lines);
            check(lines.size() == 1, "Tc one line");
            if (lines.size() == 1) {
                const double expected = (2 * (0.6 * 12 + 5.0)) / 612.0;
                check(near(lines[0].w, expected, 2e-3), "Tc 5 expands each glyph advance by 5pt");
            }
        }
        auto doc2 = open_pdf(build_simple_doc("BT /F1 12 Tf 50 Tz 72 720 Td (HE) Tj ET"));
        if (doc2) {
            std::vector<pdfdoc::PDFTextLine> lines;
            doc2->page_text_lines(0, lines);
            check(lines.size() == 1 && near(lines[0].w, (2 * 0.6 * 12 * 0.5) / 612.0, 2e-3),
                  "Tz 50 halves advance");
        }
    }

    std::printf("test_pdf_text: pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
