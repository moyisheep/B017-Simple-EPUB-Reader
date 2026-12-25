// test_pdf_raster —— pdfdoc 库 M4：扫描线光栅化（填充/奇偶规则/裁剪/描边/band 一致性）。
//
// 夹具在测试内字节级拼装（C13）；判据为像素数值与字节一致（C30）。
#include "../../src/Book/PDFDocument.h"
#include "../../src/Book/PDFDisplayList.h"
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

std::string build_doc(const std::string& content) {
    pdf_fixture::Writer w;
    const int catalog = w.add("<< /Type /Catalog /Pages 2 0 R >>");                     // 1
    w.add("<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 100 100] >>");        // 2
    w.add("<< /Type /Page /Parent 2 0 R /Contents 4 0 R >>");                           // 3
    w.add_stream("", content);                                                          // 4
    w.set_root(catalog);
    return w.build();
}

std::shared_ptr<pdfdoc::PDFDocument> open_pdf(const std::string& bytes) {
    return pdfdoc::PDFDocument::open(std::make_shared<MemSource>(bytes), pdfdoc::PDFOptions{});
}

struct Img {
    std::vector<uint8_t> px;
    int w = 0, h = 0;
    int at(int x, int y) const { return px[(static_cast<size_t>(y) * w + x) * 4]; }
};

bool render_full(pdfdoc::PDFDocument& doc, int w, int h, Img& out) {
    out.px.clear();
    out.w = w;
    out.h = h;
    return doc.render_band(0, w, h, 0, h, out.px);
}

void test_fill() {
    auto doc = open_pdf(build_doc("0.5 g 10 10 80 80 re f 1 g 20 20 40 40 re f"));
    check(doc && doc->page_count() == 1, "fill: opened");
    Img img;
    check(doc->render_band(0, 100, 100, 0, 100, img.px), "fill: render ok");
    img.w = 100;
    img.h = 100;
    check(img.px.size() == 40000, "fill: rgba size");
    check(img.at(5, 5) == 255, "fill: outside white");
    check(img.at(15, 15) > 120 && img.at(15, 15) < 136, "fill: gray 0.5");
    check(img.at(40, 60) == 255, "fill: inner white rect");
    check(img.at(85, 15) > 120 && img.at(85, 15) < 136, "fill: right band gray");
    bool alpha_ok = true;
    for (size_t i = 3; i < img.px.size(); i += 4)
        if (img.px[i] != 255) alpha_ok = false;
    check(alpha_ok, "fill: alpha opaque");
}

void test_fill_rules() {
    Img nz, eo;
    auto d1 = open_pdf(build_doc("0 g 10 10 80 80 re 20 20 40 40 re f"));
    auto d2 = open_pdf(build_doc("0 g 10 10 80 80 re 20 20 40 40 re f*"));
    check(d1->render_band(0, 100, 100, 0, 100, nz.px) && d2->render_band(0, 100, 100, 0, 100, eo.px),
          "rules: render ok");
    nz.w = nz.h = eo.w = eo.h = 100;
    check(nz.at(40, 60) == 0, "rules: nonzero fills inner");
    check(eo.at(40, 60) == 255, "rules: even-odd leaves hole");
    check(nz.at(15, 15) == 0 && eo.at(15, 15) == 0, "rules: outer ring filled both");
}

void test_clip() {
    auto doc = open_pdf(build_doc("10 10 80 80 re W n 0 g 0 0 100 100 re f"));
    Img img;
    check(doc->render_band(0, 100, 100, 0, 100, img.px), "clip: render ok");
    img.w = img.h = 100;
    check(img.at(5, 5) == 255, "clip: outside clip white");
    check(img.at(50, 50) == 0, "clip: inside clip black");
    check(img.at(95, 5) == 255, "clip: right outside white");
    check(img.at(89, 89) == 0, "clip: near clip edge black");
}

void test_stroke() {
    auto doc = open_pdf(build_doc("0 g 2 w 10 50 m 90 50 l S"));
    Img img;
    check(doc->render_band(0, 100, 100, 0, 100, img.px), "stroke: render ok");
    img.w = img.h = 100;
    check(img.at(50, 50) < 30, "stroke: line center dark");
    check(img.at(50, 40) == 255, "stroke: above line white");
    check(img.at(5, 50) == 255, "stroke: before line start white");
    check(img.at(95, 50) == 255, "stroke: after line end white");
}

void test_bands() {
    auto doc = open_pdf(build_doc("0.5 g 10 10 80 80 re f 1 g 20 20 40 40 re f 0 g 1 w 5 5 m 95 95 l S"));
    std::vector<uint8_t> full;
    check(doc->render_band(0, 200, 200, 0, 200, full), "bands: full render ok");
    std::vector<uint8_t> cat;
    const int cuts[] = {0, 37, 90, 151, 200};
    for (int i = 0; i + 1 < 5; ++i) {
        std::vector<uint8_t> band;
        const int top = cuts[i];
        const int h = cuts[i + 1] - top;
        check(doc->render_band(0, 200, 200, top, h, band), "bands: band render ok");
        check(band.size() == static_cast<size_t>(200 * h * 4), "bands: band size");
        cat.insert(cat.end(), band.begin(), band.end());
    }
    check(cat.size() == full.size() && cat == full, "bands: full equals concat of bands");
    std::vector<uint8_t> again;
    check(doc->render_band(0, 200, 200, 0, 200, again), "bands: repeat render ok");
    check(again == full, "bands: repeat deterministic");
}

void test_bad_args() {
    auto doc = open_pdf(build_doc("0 g 0 0 10 10 re f"));
    std::vector<uint8_t> v;
    check(!doc->render_band(0, 100, 100, 0, 0, v), "args: zero band height");
    check(!doc->render_band(0, 100, 100, 90, 20, v), "args: band past bottom");
    check(!doc->render_band(0, 0, 100, 0, 10, v), "args: zero width");
    check(!doc->render_band(3, 100, 100, 0, 10, v), "args: page out of range");
}

}  // namespace

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;
    test_fill();
    test_fill_rules();
    test_clip();
    test_stroke();
    test_bands();
    test_bad_args();
    std::printf("pdf_raster: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
