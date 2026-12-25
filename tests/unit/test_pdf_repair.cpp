// test_pdf_repair —— M5：损坏/截断文件的修复扫描（不崩、能读的页数 > 0、修复标记可见）。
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

const char* kToUnicode =
    "/CIDInit /ProcSet findresource begin\n12 dict begin\nbegincmap\n"
    "1 begincodespacerange\n<00> <FF>\nendcodespacerange\n"
    "7 beginbfchar\n<44> <0044>\n<45> <0045>\n<48> <0048>\n<4C> <004C>\n"
    "<4F> <004F>\n<52> <0052>\n<57> <0057>\nendbfchar\n"
    "endcmap\nend\nend\n";

// 3 页文档：每页一个内容流（"HELLO"）。
std::string build_three_page() {
    pdf_fixture::Writer w;
    const int catalog = w.add("<< /Type /Catalog /Pages 2 0 R >>");
    w.add("<< /Type /Pages /Kids [3 0 R 4 0 R 5 0 R] /Count 3 /MediaBox [0 0 200 200] >>");
    w.add("<< /Type /Page /Parent 2 0 R /Resources << /Font << /F1 9 0 R >> >> /Contents 6 0 R >>");
    w.add("<< /Type /Page /Parent 2 0 R /Resources << /Font << /F1 9 0 R >> >> /Contents 7 0 R >>");
    w.add("<< /Type /Page /Parent 2 0 R /Resources << /Font << /F1 9 0 R >> >> /Contents 8 0 R >>");
    w.add_stream("", "BT /F1 24 Tf 10 100 Td (HELLO) Tj ET");
    w.add_stream("", "BT /F1 24 Tf 10 100 Td (HELLO) Tj ET");
    w.add_stream("", "BT /F1 24 Tf 10 100 Td (HELLO) Tj ET");
    w.add("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /FirstChar 65 /LastChar 90 /Widths " +
          widths_600_26() + " /ToUnicode 10 0 R >>");
    w.add_stream("", kToUnicode);
    w.set_root(catalog);
    return w.build();
}

std::shared_ptr<pdfdoc::PDFDocument> open_bytes(const std::string& bytes) {
    return pdfdoc::PDFDocument::open(std::make_shared<MemSource>(bytes), pdfdoc::PDFOptions{});
}

int readable_pages(const pdfdoc::PDFDocument& doc) {
    int n = 0;
    for (int i = 0; i < doc.page_count(); ++i) {
        if (doc.page_text(i).find("HELLO") != std::string::npos) ++n;
    }
    return n;
}

void test_truncation() {
    const std::string full = build_three_page();
    struct Case {
        double keep;
        const char* name;
        bool must_open;
    };
    const Case cases[] = {{0.10, "10%", false}, {0.50, "50%", false}, {0.90, "90%", true}};
    for (const Case& c : cases) {
        const std::string cut = full.substr(0, static_cast<size_t>(full.size() * c.keep));
        auto doc = open_bytes(cut);
        const std::string tag = std::string("truncated ") + c.name + ": ";
        if (c.must_open) {
            check(doc != nullptr, (tag + "opens").c_str());
            if (doc) {
                check(doc->page_count() >= 1, (tag + "page count > 0").c_str());
                check(readable_pages(*doc) >= 1, (tag + "at least one readable page").c_str());
                check(doc->repaired(), (tag + "repaired flag").c_str());
            }
        } else {
            // 允许失败（nullptr），但若打开则不许崩且修复标记必须置位。
            if (doc) check(doc->repaired(), (tag + "repaired flag").c_str());
            check(true, (tag + "no crash").c_str());
        }
    }
}

void test_bad_startxref() {
    std::string full = build_three_page();
    const size_t pos = full.rfind("startxref");
    if (pos == std::string::npos) {
        check(false, "fixture has startxref");
        return;
    }
    size_t q = pos + 9;
    while (q < full.size() && (full[q] == '\n' || full[q] == '\r' || full[q] == ' ')) ++q;
    size_t r = q;
    while (r < full.size() && full[r] >= '0' && full[r] <= '9') ++r;
    full.replace(q, r - q, "9999999");
    auto doc = open_bytes(full);
    check(doc != nullptr, "bad startxref: opens via repair");
    if (doc) {
        check(doc->repaired(), "bad startxref: repaired flag");
        check(doc->page_count() == 3, "bad startxref: 3 pages recovered");
        check(readable_pages(*doc) == 3, "bad startxref: all pages readable");
    }
}

void test_garbage_robustness() {
    // 纯垃圾、截断的头部、只有头部的文件：不许崩。
    auto a = open_bytes("not a pdf at all, just text");
    check(a == nullptr, "garbage: rejected");
    auto b = open_bytes("%PDF-1.7\n");
    check(b == nullptr, "header only: rejected");
    auto c = open_bytes("");
    check(c == nullptr, "empty: rejected");
    std::string junk = "%PDF-1.7\n";
    for (int i = 0; i < 4096; ++i) junk.push_back(static_cast<char>((i * 37) & 0xFF));
    auto d = open_bytes(junk);
    check(d == nullptr || d->page_count() >= 0, "random junk: no crash");
}

}  // namespace

int main() {
    test_truncation();
    test_bad_startxref();
    test_garbage_robustness();
    std::printf("pdf_repair: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
