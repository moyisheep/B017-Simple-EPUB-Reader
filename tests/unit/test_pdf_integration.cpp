// test_pdf_integration —— M4：PDFBook（pdfdoc 后端）端到端集成。
//
// 只在 -DSR_PDF_BACKEND=pdfdoc 编译时生效（否则打印 skip 并返回 0）。
// 判据：load / spine / 特征位 / 页文本 / 文本行 zone / 像素面 / band 一致性 / 错误分类。
#include "PdfBook.h"
#include "pdf_fixture.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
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

std::string widths_600_26() {
    std::string s = "[";
    for (int i = 0; i < 26; ++i) {
        if (i) s += ' ';
        s += "600";
    }
    s += "]";
    return s;
}

std::string build_fixture(const std::string& content) {
    pdf_fixture::Writer w;
    const int catalog = w.add("<< /Type /Catalog /Pages 2 0 R >>");                          // 1
    w.add("<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 612 792] >>");              // 2
    w.add("<< /Type /Page /Parent 2 0 R /Resources << /Font << /F1 4 0 R >> >> /Contents 5 0 R >>");  // 3
    w.add("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /FirstChar 65 /LastChar 90 /Widths " +
          widths_600_26() + " /ToUnicode 6 0 R >>");                                        // 4
    w.add_stream("", content);                                                               // 5
    const std::string tu =
        "/CIDInit /ProcSet findresource begin\n12 dict begin\nbegincmap\n"
        "1 begincodespacerange\n<00> <FF>\nendcodespacerange\n"
        "7 beginbfchar\n<44> <0044>\n<45> <0045>\n<48> <0048>\n<4C> <004C>\n"
        "<4F> <004F>\n<52> <0052>\n<57> <0057>\nendbfchar\n"
        "endcmap\nend\nend\n";
    w.add_stream("", tu);                                                                    // 6
    w.set_root(catalog);
    return w.build();
}

bool contains(const std::vector<std::string>& v, const std::string& s) {
    for (const auto& e : v)
        if (e == s) return true;
    return false;
}

void run_tests(const std::string& scratch) {
    std::error_code ec;
    std::filesystem::create_directories(scratch, ec);
    const std::string pdf_path = scratch + "/pdf_integration_fixture.pdf";
    {
        const std::string bytes = build_fixture("BT /F1 24 Tf 72 700 Td (HELLO) Tj ET");
        std::ofstream f(pdf_path, std::ios::binary | std::ios::trunc);
        f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }

    PDFBook book;
    check(book.load(pdf_path), "load: fixture opens");
    check(book.get_page_count() == 1, "load: one page");
    check(book.get_spine().size() == 1, "spine: one entry");
    check(!book.get_spine().empty() && book.get_spine()[0].href == "#p1", "spine: href #p1");
    check(!book.get_ocf_package().toc.empty(), "toc: non-empty");
    check(book.get_ocf_package().toc[0].spine == 0, "toc: resolves to page 0");
    check(book.supports_text_search(), "text: text layer detected");
    const BookFormatInfo info = book.format_info();
    check(info.format_name == "PDF", "format: name");
    check(info.format_version == "v1.7", "format: version");
    check(contains(info.features, bookfmt::kPaged), "format: paged feature");
    check(contains(info.features, bookfmt::kTextLayer), "format: text_layer feature");

    const std::string page_html = book.get_string("#p1");
    check(page_html.find("#img=1") != std::string::npos, "get_string: html references image");
    const std::string text = book.get_page_text(1);
    check(text.find("HELLO") != std::string::npos, "text: page text has HELLO");
    check(book.get_plain_text(0) == text, "text: plain text channel matches");

    std::vector<sel::PageTextLine> lines;
    check(book.get_page_text_lines(0, lines), "lines: text lines available");
    bool line_ok = false;
    for (const auto& l : lines) {
        if (l.text.find("HELLO") != std::string::npos && l.x >= -0.01f && l.y >= -0.01f &&
            l.w > 0.f && l.x + l.w <= 1.01f && l.y + l.h <= 1.01f)
            line_ok = true;
    }
    check(line_ok, "lines: HELLO zone is normalized and in range");

    int w = 0, h = 0;
    check(book.image_size_hint("#img=1", w, h) && w == 1224 && h == 1584, "hint: 2x native dims");
    std::vector<uint8_t> rgba;
    int rw = 0, rh = 0;
    check(book.page_rgba("#img=1", 0, rgba, rw, rh), "rgba: page_rgba ok");
    check(rw == 1224 && rh == 1584, "rgba: dims match hint");
    check(rgba.size() == static_cast<size_t>(rw) * rh * 4, "rgba: buffer size");
    bool has_ink = false;
    for (size_t i = 0; i + 3 < rgba.size(); i += 4) {
        if (rgba[i] < 200) {
            has_ink = true;
            break;
        }
    }
    check(has_ink, "rgba: page has drawn content");

    const std::vector<uint8_t> png = book.get_binary("", "#img=1");
    check(png.size() > 8 && png[0] == 0x89 && png[1] == 'P' && png[2] == 'N' && png[3] == 'G',
          "binary: #img=1 is PNG");
    const std::vector<uint8_t> tbytes = book.get_binary("", "#text=1");
    check(std::string(tbytes.begin(), tbytes.end()).find("HELLO") != std::string::npos,
          "binary: #text=1 carries text");

    // band 一致性：整页渲染 == 两条 band 拼接
    std::vector<uint8_t> full;
    check(book.render_page_to(1, 612, 792, 0, 792, PDFBook::RenderPath::Direct, full), "band: full ok");
    std::vector<uint8_t> cat;
    for (int top : {0, 400}) {
        std::vector<uint8_t> band;
        const int bh = (top == 0) ? 400 : 392;
        check(book.render_page_to(1, 612, 792, top, bh, PDFBook::RenderPath::Direct, band),
              "band: slice ok");
        cat.insert(cat.end(), band.begin(), band.end());
    }
    check(cat == full, "band: full equals concat of bands");

    // 失败分类
    PDFBook missing;
    check(!missing.load(scratch + "/definitely_missing.pdf"), "errors: missing file fails");
    check(missing.load_error_kind() == LoadErrorKind::NotFound, "errors: missing => NotFound");
    const std::string bad_path = scratch + "/pdf_integration_bad.pdf";
    {
        std::ofstream f(bad_path, std::ios::binary | std::ios::trunc);
        f << "not a pdf at all";
    }
    PDFBook bad;
    check(!bad.load(bad_path), "errors: garbage fails");
    check(bad.load_error_kind() == LoadErrorKind::Corrupt, "errors: garbage => Corrupt");
    check(!bad.get_error().empty(), "errors: message provided");
}

}  // namespace

int main(int argc, char** argv) {
#ifndef SR_PDF_BACKEND_DOC
    (void)argc;
    (void)argv;
    std::printf("pdf_integration: skipped (pdfium backend)\n");
    return 0;
#else
    const std::string scratch = (argc > 1) ? argv[1] : ".";
    run_tests(scratch);
    std::printf("pdf_integration: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
#endif
}
