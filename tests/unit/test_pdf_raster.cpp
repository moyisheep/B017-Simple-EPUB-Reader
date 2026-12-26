// test_pdf_raster —— pdfdoc 库 M4：扫描线光栅化（填充/奇偶规则/裁剪/描边/band 一致性）。
//
// 夹具在测试内字节级拼装（C13）；判据为像素数值与字节一致（C30）。
#include "../../src/Book/PDFDocument.h"
#include "../../src/Book/PDFDisplayList.h"
#include "../../src/Book/PDFCache.h"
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

std::string read_ttf() {
    const char* candidates[] = {"C:/Windows/Fonts/arial.ttf",
                                "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                                "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
                                "/System/Library/Fonts/Supplemental/Arial.ttf",
                                "/Library/Fonts/Arial.ttf"};
    for (const char* path : candidates) {
        FILE* f = std::fopen(path, "rb");
        if (!f) continue;
        std::string out;
        char buf[1 << 16];
        size_t n = 0;
        while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
        std::fclose(f);
        if (!out.empty()) return out;
    }
    return std::string();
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

// 嵌入 TrueType（系统 arial.ttf）的简单字体页；ttf 为空时得到未嵌入字体（走系统回退）。
std::string build_text_doc(const std::string& content, const std::string& ttf) {
    pdf_fixture::Writer w;
    const int catalog = w.add("<< /Type /Catalog /Pages 2 0 R >>");                                // 1
    w.add("<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 200 100] >>");                   // 2
    w.add("<< /Type /Page /Parent 2 0 R /Resources << /Font << /F1 4 0 R >> >> /Contents 5 0 R >>");  // 3
    w.add("<< /Type /Font /Subtype /TrueType /BaseFont /Arial /FirstChar 65 /LastChar 90 /Widths " +
          widths_600_26() + " /FontDescriptor 7 0 R /ToUnicode 6 0 R >>");                         // 4
    w.add_stream("", content);                                                                     // 5
    const std::string tu =
        "/CIDInit /ProcSet findresource begin\n12 dict begin\nbegincmap\n"
        "1 begincodespacerange\n<00> <FF>\nendcodespacerange\n"
        "7 beginbfchar\n<44> <0044>\n<45> <0045>\n<48> <0048>\n<4C> <004C>\n"
        "<4F> <004F>\n<52> <0052>\n<57> <0057>\nendbfchar\n"
        "endcmap\nend\nend\n";
    w.add_stream("", tu);                                                                          // 6
    w.add("<< /Type /FontDescriptor /FontName /Arial /Flags 32 /FontBBox [0 -200 1000 900] "
          "/ItalicAngle 0 /Ascent 900 /Descent -200 /CapHeight 700 /StemV 80 /FontFile2 8 0 R >>");  // 7
    w.add_stream("", ttf);                                                                          // 8
    w.set_root(catalog);
    return w.build();
}

std::string build_image_doc(const std::string& img_dict, const std::string& img_data) {
    pdf_fixture::Writer w;
    const int catalog = w.add("<< /Type /Catalog /Pages 2 0 R >>");                                    // 1
    w.add("<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 100 100] >>");                       // 2
    w.add("<< /Type /Page /Parent 2 0 R /Resources << /XObject << /Im1 5 0 R >> >> /Contents 4 0 R >>");  // 3
    w.add_stream("", "q 100 0 0 100 0 0 cm /Im1 Do Q");                                                // 4
    w.add_stream(img_dict, img_data);                                                                  // 5
    w.set_root(catalog);
    return w.build();
}

int ink_count(const Img& img, int x0, int y0, int x1, int y1) {
    int n = 0;
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x)
            if (img.at(x, y) < 200) ++n;
    return n;
}

void test_text() {
    const std::string ttf = read_ttf();
    if (ttf.empty()) {
        std::printf("SKIP text: arial.ttf not found\n");
        return;
    }
    auto doc = open_pdf(build_text_doc("BT /F1 24 Tf 10 40 Td (HELLO) Tj ET", ttf));
    check(doc && doc->page_count() == 1, "text: opened");
    Img img;
    check(doc->render_band(0, 200, 100, 0, 100, img.px), "text: render ok");
    img.w = 200;
    img.h = 100;
    const int ink = ink_count(img, 0, 0, 200, 100);
    check(ink > 100 && ink < 4000, "text: ink count in range");
    check(ink_count(img, 0, 0, 200, 20) == 0, "text: nothing above glyphs");
    check(ink_count(img, 0, 40, 140, 75) > 50, "text: ink inside glyph band");
    check(ink_count(img, 150, 0, 200, 100) == 0, "text: nothing right of advance");
    // 文本抽取缓存：page_text 与 page_text_lines 只抽一次。
    const std::string t1 = doc->page_text(0);
    const std::string t2 = doc->page_text(0);
    std::vector<pdfdoc::PDFTextLine> tl;
    check(!t1.empty() && t1 == t2, "text: page_text stable");
    check(doc->page_text_lines(0, tl), "text: page_text_lines ok");
    check(doc->stats().text_extracts == 1, "text: extraction cached");
    // 未嵌入字体：走系统回退，仍能出墨迹。
    auto doc2 = open_pdf(build_text_doc("BT /F1 24 Tf 10 40 Td (HELLO) Tj ET", std::string()));
    Img img2;
    if (doc2 && doc2->render_band(0, 200, 100, 0, 100, img2.px)) {
        img2.w = 200;
        img2.h = 100;
        check(ink_count(img2, 0, 0, 200, 100) > 100, "text: fallback system font draws ink");
    }
}

void test_image_rgb() {
    // 2x2 未压缩 RGB：红 绿 / 蓝 白
    const std::string data("\xFF\x00\x00\x00\xFF\x00\x00\x00\xFF\xFF\xFF\xFF", 12);
    auto doc = open_pdf(build_image_doc("/Type /XObject /Subtype /Image /Width 2 /Height 2 "
                                        "/BitsPerComponent 8 /ColorSpace /DeviceRGB", data));
    check(doc && doc->page_count() == 1, "image: opened");
    Img img;
    check(doc->render_band(0, 100, 100, 0, 100, img.px), "image: render ok");
    img.w = img.h = 100;
    const size_t i_red = (25 * 100 + 25) * 4;
    const size_t i_green = (25 * 100 + 75) * 4;
    const size_t i_blue = (75 * 100 + 25) * 4;
    const size_t i_white = (75 * 100 + 75) * 4;
    check(img.px[i_red] > 200 && img.px[i_red + 1] < 50 && img.px[i_red + 2] < 50, "image: top-left red");
    check(img.px[i_green + 1] > 200 && img.px[i_green] < 50, "image: top-right green");
    check(img.px[i_blue + 2] > 200 && img.px[i_blue] < 50, "image: bottom-left blue");
    check(img.px[i_white] > 200 && img.px[i_white + 1] > 200 && img.px[i_white + 2] > 200,
          "image: bottom-right white");
    check(doc->stats().image_decodes == 1, "image: single decode cached");
}

void test_image_decode_and_limit() {
    // 1x2 灰度 + /Decode [1 0]（反相）：原值 0 → 白；255 → 黑。
    const std::string g("\x00\xFF", 2);
    auto doc = open_pdf(build_image_doc("/Type /XObject /Subtype /Image /Width 1 /Height 2 "
                                        "/BitsPerComponent 8 /ColorSpace /DeviceGray /Decode [1 0]", g));
    Img img;
    check(doc->render_band(0, 100, 100, 0, 100, img.px), "decode: render ok");
    img.w = img.h = 100;
    check(img.at(50, 25) > 240, "decode: top row inverted to white");
    check(img.at(50, 75) < 20, "decode: bottom row inverted to black");
    // 超 max_image_pixels：图像被拒，页面仍渲染成功（空白）。
    pdfdoc::PDFOptions opt;
    opt.max_image_pixels = 2;
    auto doc2 = pdfdoc::PDFDocument::open(
        std::make_shared<MemSource>(build_image_doc("/Type /XObject /Subtype /Image /Width 2 /Height 2 "
                                                    "/BitsPerComponent 8 /ColorSpace /DeviceRGB",
                                                    std::string("\xFF\x00\x00\x00\xFF\x00\x00\x00\xFF\xFF\xFF\xFF", 12))),
        opt);
    Img img2;
    check(doc2 && doc2->render_band(0, 100, 100, 0, 100, img2.px), "limit: render ok");
    img2.w = img2.h = 100;
    check(img2.at(25, 25) == 255, "limit: oversized image skipped");
}

void test_inline_image() {
    // 未压缩 2x2 RGB 内联图像（BI 键名缩写、CS 缩写 /RGB）：红 绿 / 蓝 白。
    const std::string raw("\xFF\x00\x00\x00\xFF\x00\x00\x00\xFF\xFF\xFF\xFF", 12);
    std::string content = "q 100 0 0 100 0 0 cm BI /W 2 /H 2 /BPC 8 /CS /RGB ID ";
    content += raw;
    content += "\nEI Q";
    auto doc = open_pdf(build_doc(content));
    check(doc && doc->page_count() == 1, "inline: opened");
    Img img;
    check(doc->render_band(0, 100, 100, 0, 100, img.px), "inline: render ok");
    img.w = img.h = 100;
    const size_t i_red = (25 * 100 + 25) * 4;
    const size_t i_green = (25 * 100 + 75) * 4;
    const size_t i_blue = (75 * 100 + 25) * 4;
    const size_t i_white = (75 * 100 + 75) * 4;
    check(img.px[i_red] > 200 && img.px[i_red + 1] < 50 && img.px[i_red + 2] < 50, "inline: top-left red");
    check(img.px[i_green + 1] > 200 && img.px[i_green] < 50, "inline: top-right green");
    check(img.px[i_blue + 2] > 200 && img.px[i_blue] < 50, "inline: bottom-left blue");
    check(img.px[i_white] > 200 && img.px[i_white + 1] > 200 && img.px[i_white + 2] > 200,
          "inline: bottom-right white");
    // 再渲染一次 band：内联图像走缓存，不重复解码。
    std::vector<uint8_t> again;
    check(doc->render_band(0, 100, 100, 0, 100, again), "inline: second render ok");
    check(doc->stats().image_decodes == 1, "inline: single decode cached");

    // 带滤镜（AHx）内联图像：长度不可预算，走 EI 扫描 + 滤镜解码。
    const std::string content2 =
        "q 100 0 0 100 0 0 cm BI /W 2 /H 2 /BPC 8 /CS /RGB /F /AHx ID "
        "FF000000FF000000FFFFFFFF>\r\nEI Q";
    auto doc2 = open_pdf(build_doc(content2));
    Img img2;
    check(doc2 && doc2->render_band(0, 100, 100, 0, 100, img2.px), "inline: filtered render ok");
    img2.w = img2.h = 100;
    check(img2.px[i_red] > 200 && img2.px[i_red + 1] < 50, "inline: filtered top-left red");
    check(img2.px[i_white] > 200 && img2.px[i_white + 1] > 200 && img2.px[i_white + 2] > 200,
          "inline: filtered bottom-right white");
}

void test_path_ctm() {
    // 页内 cm 变换路径：0.5 缩放 + 平移 (50,50) 的 40x40 方块 → 页坐标 (50..70, 50..70)。
    auto doc = open_pdf(build_doc("q 0.5 0 0 0.5 50 50 cm 0 0 40 40 re f Q"));
    Img img;
    check(doc && doc->render_band(0, 100, 100, 0, 100, img.px), "path ctm: render ok");
    img.w = img.h = 100;
    check(img.at(60, 40) < 60, "path ctm: transformed rect painted");
    check(img.at(60, 15) > 240, "path ctm: above rect stays white");
}

void test_form_xobject() {
    // 嵌套 Form XObject：页 /Fm1 Do → Fm1（Matrix 平移 10,10）→ /Fm2 Do
    // → Fm2（Matrix 平移 20,0）填充 20x20 黑块 → 页坐标 (30..50, 10..30)。
    pdf_fixture::Writer w;
    const int catalog = w.add("<< /Type /Catalog /Pages 2 0 R >>");
    w.add("<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 100 100] >>");
    w.add("<< /Type /Page /Parent 2 0 R /Resources << /XObject << /Fm1 5 0 R >> >> /Contents 4 0 R >>");
    w.add_stream("", "/Fm1 Do");
    w.add_stream("/Type /XObject /Subtype /Form /BBox [0 0 50 50] /Matrix [1 0 0 1 10 10] "
                 "/Resources << /XObject << /Fm2 6 0 R >> >>",
                 "/Fm2 Do");
    w.add_stream("/Type /XObject /Subtype /Form /BBox [0 0 20 20] /Matrix [1 0 0 1 20 0] "
                 "/Resources << >>",
                 "0 0 0 rg 0 0 20 20 re f");
    w.set_root(catalog);
    auto doc = open_pdf(w.build());
    check(doc && doc->page_count() == 1, "form: opened");
    Img img;
    check(doc->render_band(0, 100, 100, 0, 100, img.px), "form: render ok");
    img.w = img.h = 100;
    check(img.at(40, 80) < 60, "form: nested matrix rect painted");
    check(img.at(15, 80) > 240, "form: outside rect stays white");
    check(img.at(40, 40) > 240, "form: below rect stays white");

    // 自引用 Form（循环）：深度守卫后仍返回，无栈溢出。
    pdf_fixture::Writer w2;
    const int c2 = w2.add("<< /Type /Catalog /Pages 2 0 R >>");
    w2.add("<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 100 100] >>");
    w2.add("<< /Type /Page /Parent 2 0 R /Resources << /XObject << /Fm1 5 0 R >> >> /Contents 4 0 R >>");
    w2.add_stream("", "/Fm1 Do");
    w2.add_stream("/Type /XObject /Subtype /Form /BBox [0 0 20 20] "
                  "/Resources << /XObject << /Fm1 5 0 R >> >>",
                  "0 0 0 rg 0 0 10 10 re f /Fm1 Do");
    w2.set_root(c2);
    auto doc2 = open_pdf(w2.build());
    Img img2;
    check(doc2 && doc2->render_band(0, 100, 100, 0, 100, img2.px), "form: cyclic render ok");
}

void test_alpha() {
    // ExtGState /ca 0.5：半透明填充与描边（白底上 50% 黑 ≈ 128 灰度）。
    pdf_fixture::Writer w;
    const int catalog = w.add("<< /Type /Catalog /Pages 2 0 R >>");
    w.add("<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 100 100] >>");
    w.add("<< /Type /Page /Parent 2 0 R /Resources << /ExtGState << /GS1 5 0 R >> >> /Contents 4 0 R >>");
    w.add_stream("", "q /GS1 gs 0 0 0 rg 0 60 100 40 re f 4 w 0 0 0 RG 10 30 m 90 30 l S Q");
    w.add("<< /Type /ExtGState /ca 0.5 /CA 0.5 >>");
    w.set_root(catalog);
    auto doc = open_pdf(w.build());
    Img img;
    check(doc && doc->render_band(0, 100, 100, 0, 100, img.px), "alpha: render ok");
    img.w = img.h = 100;
    check(img.at(50, 20) > 100 && img.at(50, 20) < 160, "alpha: half-transparent fill");
    check(img.at(50, 70) > 80 && img.at(50, 70) < 180, "alpha: half-transparent stroke");
    check(img.at(50, 95) > 240, "alpha: untouched area stays white");
}

void test_shading() {
    // 轴（ShadingType 2）黑白线性渐变：x=0 黑 → x=100 白。
    pdf_fixture::Writer w;
    const int catalog = w.add("<< /Type /Catalog /Pages 2 0 R >>");
    w.add("<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 100 100] >>");
    w.add("<< /Type /Page /Parent 2 0 R /Resources << /Shading << /Sh1 5 0 R >> >> /Contents 4 0 R >>");
    w.add_stream("", "q 0 0 100 100 re W n /Sh1 sh Q");
    w.add("<< /ShadingType 2 /ColorSpace /DeviceRGB /Coords [0 0 100 0] /Extend [true true] "
          "/Function << /FunctionType 2 /Domain [0 1] /C0 [0 0 0] /C1 [1 1 1] /N 1 >> >>");
    w.set_root(catalog);
    auto doc = open_pdf(w.build());
    Img img;
    check(doc && doc->render_band(0, 100, 100, 0, 100, img.px), "shading: axial render ok");
    img.w = img.h = 100;
    const int left = img.at(25, 50), right = img.at(75, 50);
    check(left > 40 && left < 90, "shading: axial low-x quarter is dark gray");
    check(right > 160 && right < 220, "shading: axial high-x quarter is light gray");

    // 径向（ShadingType 3）：中心红 → 半径 50 处蓝。
    pdf_fixture::Writer w2;
    const int c2 = w2.add("<< /Type /Catalog /Pages 2 0 R >>");
    w2.add("<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 100 100] >>");
    w2.add("<< /Type /Page /Parent 2 0 R /Resources << /Shading << /Sh2 5 0 R >> >> /Contents 4 0 R >>");
    w2.add_stream("", "q 0 0 100 100 re W n /Sh2 sh Q");
    w2.add("<< /ShadingType 3 /ColorSpace /DeviceRGB /Coords [50 50 0 50 50 50] /Extend [true true] "
           "/Function << /FunctionType 2 /Domain [0 1] /C0 [1 0 0] /C1 [0 0 1] /N 1 >> >>");
    w2.set_root(c2);
    auto doc2 = open_pdf(w2.build());
    Img img2;
    check(doc2 && doc2->render_band(0, 100, 100, 0, 100, img2.px), "shading: radial render ok");
    img2.w = img2.h = 100;
    const size_t ic = (50 * 100 + 50) * 4;
    check(img2.px[ic] > 200 && img2.px[ic + 2] < 60, "shading: radial center is red");
    const int bx = img2.px[(50 * 100 + 95) * 4], by = img2.px[(50 * 100 + 95) * 4 + 2];
    check(by > 180 && bx < 90, "shading: radial edge is blue");
}

void test_image_smask_cycle() {
    // /SMask 指向自身：递归必须在深度上限处停下（原实现会栈溢出）。
    pdf_fixture::Writer w;
    const int catalog = w.add("<< /Type /Catalog /Pages 2 0 R >>");
    w.add("<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 100 100] >>");
    w.add("<< /Type /Page /Parent 2 0 R /Resources << /XObject << /Im1 5 0 R >> >> /Contents 4 0 R >>");
    w.add_stream("", "q 100 0 0 100 0 0 cm /Im1 Do Q");
    w.add_stream("/Type /XObject /Subtype /Image /Width 2 /Height 2 /BitsPerComponent 8 "
                 "/ColorSpace /DeviceRGB /SMask 5 0 R",
                 std::string("\xFF\x00\x00\x00\xFF\x00\x00\x00\xFF\xFF\xFF\xFF", 12));
    w.set_root(catalog);
    auto doc = open_pdf(w.build());
    Img img;
    check(doc && doc->render_band(0, 100, 100, 0, 100, img.px), "smask cycle: render ok");
    img.w = img.h = 100;
    const size_t ism = (25 * 100 + 25) * 4;
    check(img.px[ism] > 200 && img.px[ism + 1] < 50, "smask cycle: image still drawn");
}

void test_cache_limits() {
    // display_list_cache_bytes=1（keep_last）：两页交替渲染时第一页的 DisplayList 被淘汰 → 重解。
    pdf_fixture::Writer w;
    const int catalog = w.add("<< /Type /Catalog /Pages 2 0 R >>");
    w.add("<< /Type /Pages /Kids [3 0 R 5 0 R] /Count 2 /MediaBox [0 0 100 100] >>");
    w.add("<< /Type /Page /Parent 2 0 R /Contents 4 0 R >>");
    w.add_stream("", "0 0 10 10 re f");
    w.add("<< /Type /Page /Parent 2 0 R /Contents 6 0 R >>");
    w.add_stream("", "0 0 10 10 re f");
    w.set_root(catalog);
    pdfdoc::PDFOptions opt;
    opt.display_list_cache_bytes = 1;
    auto doc = pdfdoc::PDFDocument::open(std::make_shared<MemSource>(w.build()), opt);
    std::vector<uint8_t> px;
    check(doc && doc->render_band(0, 50, 50, 0, 50, px), "cache: page 0 render");
    check(doc->render_band(1, 50, 50, 0, 50, px), "cache: page 1 render");
    check(doc->render_band(0, 50, 50, 0, 50, px), "cache: page 0 render again");
    check(doc->stats().content_interprets == 3, "cache: display list evicted under byte cap");

    // image_cache_bytes=1（keep_last）：同页两张图交替取 → LRU 容量 1，两次渲染各解码 2 次共 4。
    pdf_fixture::Writer w2;
    const int c2 = w2.add("<< /Type /Catalog /Pages 2 0 R >>");
    w2.add("<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 100 100] >>");
    w2.add("<< /Type /Page /Parent 2 0 R /Resources << /XObject << /Im1 5 0 R /Im2 6 0 R >> >> "
           "/Contents 4 0 R >>");
    w2.add_stream("", "/Im1 Do /Im2 Do");
    const std::string img_dict = "/Type /XObject /Subtype /Image /Width 2 /Height 2 "
                                 "/BitsPerComponent 8 /ColorSpace /DeviceRGB";
    const std::string img_data("\xFF\x00\x00\x00\xFF\x00\x00\x00\xFF\xFF\xFF\xFF", 12);
    w2.add_stream(img_dict, img_data);
    w2.add_stream(img_dict, img_data);
    w2.set_root(c2);
    pdfdoc::PDFOptions opt2;
    opt2.image_cache_bytes = 1;
    auto doc2 = pdfdoc::PDFDocument::open(std::make_shared<MemSource>(w2.build()), opt2);
    check(doc2 && doc2->render_band(0, 100, 100, 0, 100, px), "cache: image page render 1");
    check(doc2->render_band(0, 100, 100, 0, 100, px), "cache: image page render 2");
    check(doc2->stats().image_decodes == 4, "cache: image cache evicted under byte cap");
}

void test_image_cap_zero() {
    // max_image_pixels=0：闸门退回默认上限，合法小图照常解码。
    pdfdoc::PDFOptions opt;
    opt.max_image_pixels = 0;
    const std::string data("\xFF\x00\x00\x00\xFF\x00\x00\x00\xFF\xFF\xFF\xFF", 12);
    auto doc = pdfdoc::PDFDocument::open(
        std::make_shared<MemSource>(build_image_doc("/Type /XObject /Subtype /Image /Width 2 /Height 2 "
                                                    "/BitsPerComponent 8 /ColorSpace /DeviceRGB", data)),
        opt);
    Img img;
    check(doc && doc->render_band(0, 100, 100, 0, 100, img.px), "cap zero: render ok");
    img.w = img.h = 100;
    const size_t ip = (25 * 100 + 25) * 4;
    check(img.px[ip] > 200 && img.px[ip + 1] < 50, "cap zero: image decoded");
    check(doc->stats().image_decodes == 1, "cap zero: single decode");
}

void test_image_devicen_cap() {
    // /DeviceN 分量数来自文件：40 个分量名应被截到上限，样本不足则整图放弃（不溢出/不崩）。
    std::string names;
    for (int i = 0; i < 40; ++i) names += "/c" + std::to_string(i) + " ";
    const std::string dict = "/Type /XObject /Subtype /Image /Width 2 /Height 2 /BitsPerComponent 8 "
                             "/ColorSpace [/DeviceN [" + names + "] /DeviceRGB 100 << >>]";
    const std::string data("\xFF\x00\x00\x00\xFF\x00\x00\x00\xFF\xFF\xFF\xFF", 12);
    auto doc = open_pdf(build_image_doc(dict, data));
    Img img;
    check(doc && doc->render_band(0, 100, 100, 0, 100, img.px), "devicen: render ok");
    img.w = img.h = 100;
    check(img.at(25, 25) == 255, "devicen: undersized samples rejected");
}

void test_extreme_coords() {
    // 极端坐标（1e30）路径：坐标落点必须夹到 int 范围（直接 static_cast 是 UB），且不影响后续绘制。
    auto doc = open_pdf(build_doc("1e30 1e30 m 1e30 1e29 l 1e29 1e30 l h f 0 0 10 10 re f"));
    Img img;
    check(doc && doc->render_band(0, 100, 100, 0, 100, img.px), "extreme: render ok");
    img.w = img.h = 100;
    check(img.at(5, 95) < 60, "extreme: following rect still drawn");
    check(img.at(50, 50) > 240, "extreme: page center stays white");
}

void test_interpret_budget() {
    // 一页里反复 /Fm1 Do 超过 Form 总次数预算（4096）：多出的计入 unsupported，渲染仍返回。
    std::string content;
    for (int i = 0; i < 5000; ++i) content += "/Fm1 Do ";
    pdf_fixture::Writer w;
    const int catalog = w.add("<< /Type /Catalog /Pages 2 0 R >>");
    w.add("<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 100 100] >>");
    w.add("<< /Type /Page /Parent 2 0 R /Resources << /XObject << /Fm1 5 0 R >> >> /Contents 4 0 R >>");
    w.add_stream("", content);
    w.add_stream("/Type /XObject /Subtype /Form /BBox [0 0 1 1] /Resources << >>", "");
    w.set_root(catalog);
    auto doc = open_pdf(w.build());
    Img img;
    check(doc && doc->render_band(0, 100, 100, 0, 100, img.px), "budget: render ok");
    check(doc->stats().unsupported_ops > 500, "budget: form runs capped");
}

void test_cache_zero_contract() {
    // object_cache_bytes=0 语义是"不缓存"（PDFCache max_bytes=0 不再保留条目）。
    pdfdoc::PDFCache<int, int> c(0, true);
    c.put(7, 42, 1);
    int v = 0;
    check(!c.get(7, v), "cache: zero byte cap stores nothing");
    pdfdoc::PDFOptions opt;
    opt.object_cache_bytes = 0;
    auto doc = pdfdoc::PDFDocument::open(std::make_shared<MemSource>(build_doc("0 0 10 10 re f")), opt);
    Img img;
    check(doc && doc->render_band(0, 100, 100, 0, 100, img.px), "cache: doc renders with zero object cache");
}

void test_image_mask() {
    // 1-bit /ImageMask（2x2，Decode [0 1]：样本 0 = 涂色）：行0=01、行1=10 → 左上/右下着色。
    // 填充色设为红色：掩膜应按当前填充色着色，背景透明（保持白底）。
    pdf_fixture::Writer w;
    const int catalog = w.add("<< /Type /Catalog /Pages 2 0 R >>");
    w.add("<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 100 100] >>");
    w.add("<< /Type /Page /Parent 2 0 R /Resources << /XObject << /Im1 5 0 R >> >> /Contents 4 0 R >>");
    w.add_stream("", "q 100 0 0 100 0 0 cm 1 0 0 rg /Im1 Do Q");
    w.add_stream("/Type /XObject /Subtype /Image /Width 2 /Height 2 /ImageMask true "
                 "/BitsPerComponent 1 /Decode [0 1]", std::string("\x40\x80", 2));
    w.set_root(catalog);
    auto doc = open_pdf(w.build());
    Img img;
    check(doc && doc->render_band(0, 100, 100, 0, 100, img.px), "mask: render ok");
    img.w = img.h = 100;
    const size_t i_ink = (25 * 100 + 25) * 4;    // 左上：涂色 → 红
    const size_t i_bg = (25 * 100 + 75) * 4;     // 右上：透明 → 白
    const size_t i_ink2 = (75 * 100 + 75) * 4;   // 右下：涂色 → 红
    check(img.px[i_ink] > 200 && img.px[i_ink + 1] < 60 && img.px[i_ink + 2] < 60,
          "mask: painted area uses fill color");
    check(img.px[i_bg] > 240 && img.px[i_bg + 1] > 240 && img.px[i_bg + 2] > 240,
          "mask: background stays transparent (white)");
    check(img.px[i_ink2] > 200 && img.px[i_ink2 + 1] < 60, "mask: bottom-right painted");
}

void test_color_operators() {
    // cs/sc/scn/SC/SCN（设备色彩空间）：3 个数值 = RGB。
    auto doc = open_pdf(build_doc("0 0 1 sc 0 0 100 40 re f 1 0 0 SC 8 w 10 80 m 90 80 l S"));
    Img img;
    check(doc && doc->render_band(0, 100, 100, 0, 100, img.px), "colop: render ok");
    img.w = img.h = 100;
    const size_t i_fill = (80 * 100 + 50) * 4;
    const size_t i_stroke = (20 * 100 + 50) * 4;
    check(img.px[i_fill + 2] > 200 && img.px[i_fill] < 60, "colop: sc sets blue fill");
    check(img.px[i_stroke] > 200 && img.px[i_stroke + 2] < 60, "colop: SC sets red stroke");
}

void test_type3_font() {
    // Type3 字体：/CharProcs 内容流 + /FontMatrix（0.001）。字形 'A'(65) 是 500x500 方块。
    // 40pt 字号 → 20pt 方块位于 (10,40)（基线原点）。
    pdf_fixture::Writer w;
    const int catalog = w.add("<< /Type /Catalog /Pages 2 0 R >>");
    w.add("<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 200 100] >>");
    w.add("<< /Type /Page /Parent 2 0 R /Resources << /Font << /F1 4 0 R >> >> /Contents 5 0 R >>");
    w.add("<< /Type /Font /Subtype /Type3 /FontBBox [0 0 1000 1000] /FontMatrix [0.001 0 0 0.001 0 0] "
          "/CharProcs << /square 6 0 R >> /Encoding << /Type /Encoding /Differences [65 /square] >> "
          "/FirstChar 65 /LastChar 65 /Widths [1000] /Resources << >> >>");
    w.add_stream("", "BT /F1 40 Tf 10 40 Td (A) Tj ET");
    w.add_stream("", "500 0 0 0 500 500 d1 0 0 500 500 re f");
    w.set_root(catalog);
    auto doc = open_pdf(w.build());
    Img img;
    check(doc && doc->render_band(0, 200, 100, 0, 100, img.px), "type3: render ok");
    img.w = 200;
    img.h = 100;
    // 方块页坐标 (10..30, 40..60) → 设备 y = 100 - 60..100 - 40 = 40..60。
    check(ink_count(img, 0, 0, 200, 100) > 200, "type3: glyph drew ink");
    check(img.at(20, 50) < 60, "type3: inside glyph square is black");
    check(img.at(60, 50) > 240, "type3: right of glyph stays white");
    check(img.at(20, 80) > 240, "type3: above glyph stays white");
}

void test_annot_appearance() {
    // 注解外观：/Annots → /AP /N 表单流，/BBox [0 0 1 1] 映射到 /Rect [60 60 80 80]。
    pdf_fixture::Writer w;
    const int catalog = w.add("<< /Type /Catalog /Pages 2 0 R >>");
    w.add("<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 100 100] >>");
    w.add("<< /Type /Page /Parent 2 0 R /Contents 4 0 R /Annots [5 0 R] >>");
    w.add_stream("", " ");
    w.add("<< /Type /Annot /Subtype /Square /Rect [60 60 80 80] /AP << /N 6 0 R >> >>");
    w.add_stream("/Type /XObject /Subtype /Form /BBox [0 0 1 1] /Resources << >>",
                 "0 0 1 1 re f");
    w.set_root(catalog);
    auto doc = open_pdf(w.build());
    Img img;
    check(doc && doc->render_band(0, 100, 100, 0, 100, img.px), "annot: render ok");
    img.w = img.h = 100;
    check(img.at(70, 30) < 60, "annot: appearance painted inside Rect");
    check(img.at(30, 30) > 240, "annot: outside Rect stays white");
    check(img.at(70, 70) > 240, "annot: above Rect stays white");
}

void test_tiling_pattern() {
    // 平铺图案：1x1 红 tile，XStep/YStep 2，填充 [0,0,20,20] 的矩形 → 2x2 网格红块 + 白间隔。
    pdf_fixture::Writer w;
    const int catalog = w.add("<< /Type /Catalog /Pages 2 0 R >>");
    w.add("<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 100 100] >>");
    w.add("<< /Type /Page /Parent 2 0 R /Contents 5 0 R "
          "/Resources << /Pattern << /P1 4 0 R >> >> >>");
    w.add_stream("/Type /Pattern /PatternType 1 /PaintType 1 /TilingType 1 /BBox [0 0 1 1] "
                 "/XStep 2 /YStep 2 /Resources << >>",
                 "1 0 0 rg 0 0 1 1 re f");
    w.add_stream("", "/Pattern cs /P1 scn 0 0 20 20 re f");
    w.set_root(catalog);
    auto doc = open_pdf(w.build());
    Img img;
    check(doc && doc->render_band(0, 100, 100, 0, 100, img.px), "pattern: render ok");
    img.w = img.h = 100;
    // 设备像素中心 (x+0.5, 99.5-y) 对应页坐标；tile 覆盖 [0,1] 与 [2,3]…，间隔在 [1,2] 与 [3,4]…。
    const int i00 = (static_cast<size_t>(99) * 100 + 0) * 4;   // 页 (0.5, 0.5)：tile (0,0) 内
    const int i_gap = (static_cast<size_t>(99) * 100 + 1) * 4; // 页 (1.5, 0.5)：tile 间隔
    const int i_next = (static_cast<size_t>(99) * 100 + 2) * 4; // 页 (2.5, 0.5)：tile (1,0) 内
    const int i_upper = (static_cast<size_t>(97) * 100 + 0) * 4;  // 页 (0.5, 2.5)：tile (0,1) 内
    check(img.px[i00] > 200 && img.px[i00 + 1] < 80, "pattern: first tile is red");
    check(img.px[i_gap] > 240 && img.px[i_gap + 1] > 240, "pattern: gap between tiles stays white");
    check(img.px[i_next] > 200 && img.px[i_next + 1] < 80, "pattern: tiling repeats along x");
    check(img.px[i_upper] > 200 && img.px[i_upper + 1] < 80, "pattern: tiling repeats along y");
    const int i_out = (static_cast<size_t>(50) * 100 + 50) * 4;   // 页 (50,50) 超出填充矩形
    check(img.px[i_out] > 240 && img.px[i_out + 1] > 240, "pattern: outside filled rect stays white");
    // 图案设色后切回纯色：0 g 应清掉图案名，矩形回到纯色而不是继续平铺。
    pdf_fixture::Writer w2;
    const int cat2 = w2.add("<< /Type /Catalog /Pages 2 0 R >>");
    w2.add("<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 100 100] >>");
    w2.add("<< /Type /Page /Parent 2 0 R /Contents 5 0 R /Resources << /Pattern << /P1 4 0 R >> >> >>");
    w2.add_stream("/Type /Pattern /PatternType 1 /PaintType 1 /TilingType 1 /BBox [0 0 1 1] "
                  "/XStep 2 /YStep 2 /Resources << >>",
                  "1 0 0 rg 0 0 1 1 re f");
    w2.add_stream("", "/Pattern cs /P1 scn 0 g 60 60 30 30 re f");
    w2.set_root(cat2);
    auto doc2 = open_pdf(w2.build());
    Img img2;
    check(doc2 && doc2->render_band(0, 100, 100, 0, 100, img2.px), "pattern: solid color render ok");
    img2.w = img2.h = 100;
    check(img2.at(61, 30) < 60 && img2.at(63, 30) < 60 && img2.at(65, 30) < 60,
          "pattern: solid color after pattern clears tiling");
}

void test_dashed_stroke() {
    // 虚线：2 宽、[4 4] 0 d 的水平线 → 开段 [10,14) / [18,22)… 与关段交替。
    auto doc = open_pdf(build_doc("2 w [4 4] 0 d 10 50 m 90 50 l S"));
    Img img;
    check(doc && doc->render_band(0, 100, 100, 0, 100, img.px), "dash: render ok");
    img.w = img.h = 100;
    check(img.at(12, 49) < 60, "dash: on-segment is stroked");
    check(img.at(16, 49) > 240, "dash: off-segment stays white");
    check(img.at(20, 49) < 60, "dash: pattern repeats along the line");
    // phase 4 = 跳过第一个开段：起点处应为关段，x=18.5 落在开段。
    auto doc2 = open_pdf(build_doc("2 w [4 4] 4 d 10 50 m 90 50 l S"));
    Img img2;
    check(doc2 && doc2->render_band(0, 100, 100, 0, 100, img2.px), "dash: phase render ok");
    img2.w = img2.h = 100;
    check(img2.at(12, 49) > 240, "dash: phase shifts pattern to off at start");
    check(img2.at(16, 49) < 60, "dash: phase restores on-segment at offset 4");
    check(img2.at(20, 49) > 240, "dash: phase keeps alternating afterwards");
    // 空数组 = 实线。
    auto doc3 = open_pdf(build_doc("2 w [] 0 d 10 50 m 90 50 l S"));
    Img img3;
    check(doc3 && doc3->render_band(0, 100, 100, 0, 100, img3.px), "dash: empty array render ok");
    img3.w = img3.h = 100;
    check(img3.at(16, 49) < 60, "dash: empty array falls back to solid stroke");
}

void test_shading_extra_functions() {
    // FunctionType 4（PostScript 计算器）dup 0 exch 1 exch sub：t -> [t, 0, 1-t]，左蓝右红。
    pdf_fixture::Writer w;
    const int catalog = w.add("<< /Type /Catalog /Pages 2 0 R >>");
    w.add("<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 100 100] >>");
    w.add("<< /Type /Page /Parent 2 0 R /Resources << /Shading << /Sh4 5 0 R >> >> /Contents 4 0 R >>");
    w.add_stream("", "q 0 0 100 100 re W n /Sh4 sh Q");
    w.add("<< /ShadingType 2 /ColorSpace /DeviceRGB /Coords [0 0 100 0] /Extend [true true] "
          "/Function 6 0 R >>");
    w.add_stream("/FunctionType 4 /Domain [0 1] /Range [0 1 0 1 0 1]",
                 "dup 0 exch 1 exch sub");
    w.set_root(catalog);
    auto doc = open_pdf(w.build());
    Img img;
    check(doc && doc->render_band(0, 100, 100, 0, 100, img.px), "shading fn4: render ok");
    img.w = img.h = 100;
    const int i_left = (static_cast<size_t>(50) * 100 + 10) * 4;
    const int i_right = (static_cast<size_t>(50) * 100 + 90) * 4;
    check(img.px[i_left + 2] > 150 && img.px[i_left] < 120, "shading fn4: left is blue-dominant");
    check(img.px[i_right] > 150 && img.px[i_right + 2] < 120, "shading fn4: right is red-dominant");

    // FunctionType 0（采样，2 个样本 / 8 位）：t=0 蓝 → t=1 红。
    pdf_fixture::Writer w2;
    const int cat2 = w2.add("<< /Type /Catalog /Pages 2 0 R >>");
    w2.add("<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 100 100] >>");
    w2.add("<< /Type /Page /Parent 2 0 R /Resources << /Shading << /Sh0 5 0 R >> >> /Contents 4 0 R >>");
    w2.add_stream("", "q 0 0 100 100 re W n /Sh0 sh Q");
    w2.add("<< /ShadingType 2 /ColorSpace /DeviceRGB /Coords [0 0 100 0] /Extend [true true] "
           "/Function 6 0 R >>");
    std::string samples;
    samples.push_back(static_cast<char>(0));
    samples.push_back(static_cast<char>(0));
    samples.push_back(static_cast<char>(255));
    samples.push_back(static_cast<char>(255));
    samples.push_back(static_cast<char>(0));
    samples.push_back(static_cast<char>(0));
    w2.add_stream("/FunctionType 0 /Domain [0 1] /Range [0 1 0 1 0 1] /Size [2] /BitsPerSample 8",
                  samples);
    w2.set_root(cat2);
    auto doc2 = open_pdf(w2.build());
    Img img2;
    check(doc2 && doc2->render_band(0, 100, 100, 0, 100, img2.px), "shading fn0: render ok");
    img2.w = img2.h = 100;
    const int j_left = (static_cast<size_t>(50) * 100 + 10) * 4;
    const int j_right = (static_cast<size_t>(50) * 100 + 90) * 4;
    check(img2.px[j_left + 2] > 150 && img2.px[j_left] < 120, "shading fn0: left is blue-dominant");
    check(img2.px[j_right] > 150 && img2.px[j_right + 2] < 120, "shading fn0: right is red-dominant");
}

void test_clip_path_shape() {
    // 三角形裁剪（10,10)-(90,10)-(10,90)：x+y<=100 的区域被裁剪路径覆盖，全页填充只留下三角形。
    auto doc = open_pdf(build_doc("q 10 10 m 90 10 l 10 90 l h W n 0 0 100 100 re f Q"));
    Img img;
    check(doc && doc->render_band(0, 100, 100, 0, 100, img.px), "clip_path: render ok");
    img.w = img.h = 100;
    // 设备 (19,79) -> 页 (19.5,20.5)，x+y=40 在三角形内。
    check(img.at(19, 79) < 60, "clip_path: inside triangle is filled");
    // 设备 (79,19) -> 页 (79.5,80.5)，x+y=160 在斜边外。
    check(img.at(79, 19) > 240, "clip_path: outside hypotenuse stays white");
    // 设备 (59,39) -> 页 (59.5,60.5)，x+y=120：bbox 内但形状外。
    check(img.at(59, 39) > 240, "clip_path: bbox corner inside-clip-box is clipped");
    // 设备 (5,95) -> 页 (5.5,4.5)：bbox 外。
    check(img.at(5, 95) > 240, "clip_path: outside bbox stays white");
}

void test_clip_restore() {
    // q/Q 裁剪作用域：三角形裁剪只在 q..Q 内生效，Q 之后的全页填充恢复完整。
    auto doc = open_pdf(build_doc(
        "q 10 10 m 90 10 l 10 90 l h W n 0 0 30 30 re f Q 0 0 100 100 re f"));
    Img img;
    check(doc && doc->render_band(0, 100, 100, 0, 100, img.px), "clip_restore: render ok");
    img.w = img.h = 100;
    // 设备 (79,19) -> 页 (79.5,80.5) 在三角形外，但 Q 之后的全页填充应把它涂黑。
    check(img.at(79, 19) < 60, "clip_restore: QR restores unclipped painting after Q");
    check(img.at(59, 39) < 60, "clip_restore: QR whole page filled after Q");
}

void test_line_caps_joins() {
    // 线帽：4 宽水平线终点 (20,50)/(80,50)。平头不出端点，圆头/方头伸出。
    auto render = [&](const std::string& content) {
        auto d = open_pdf(build_doc(content));
        Img im;
        const bool ok = d && d->render_band(0, 100, 100, 0, 100, im.px);
        im.w = im.h = 100;
        if (!ok) im.px.assign(100 * 100 * 4, 0);
        return im;
    };
    const Img butt = render("4 w 0 J 20 50 m 80 50 l S");
    const Img round = render("4 w 1 J 20 50 m 80 50 l S");
    const Img square = render("4 w 2 J 20 50 m 80 50 l S");
    // 设备 (19,49) -> 页 (19.5,50.5)：刚好在端点左侧。
    check(butt.at(19, 49) > 240, "cap: butt stops at the endpoint");
    check(round.at(19, 49) < 60, "cap: round extends past the endpoint");
    check(square.at(19, 49) < 60, "cap: square extends past the endpoint");
    // 设备 (18,48) -> 页 (18.5,51.5)：圆头斜边只擦到一角（部分覆盖），方头整块盖住。
    check(round.at(18, 48) > 120 && round.at(18, 48) < 220,
          "cap: round partially covers the diagonal corner");
    check(square.at(18, 48) < 60, "cap: square fills the diagonal corner");

    // 连接：4 宽折线 (20,20)->(60,20)->(60,60)；外角 (62,18) 区域。
    const Img miter = render("4 w 0 j 10 M 20 20 m 60 20 l 60 60 l S");
    const Img bevel = render("4 w 2 j 20 20 m 60 20 l 60 60 l S");
    const Img rjoin = render("4 w 1 j 20 20 m 60 20 l 60 60 l S");
    // 设备 (61,81) -> 页 (61.5,18.5)：斜接尖角整块黑；斜切只到边界外（全白）；圆角擦到一角。
    check(miter.at(61, 81) < 60, "join: miter fills the outer corner spike");
    check(bevel.at(61, 81) > 240, "join: bevel cuts the outer corner");
    check(rjoin.at(61, 81) > 120 && rjoin.at(61, 81) < 220,
          "join: round corner covers the corner region partially");
    // 斜接上限：1 M 时尖角退化为斜切。
    const Img limited = render("4 w 0 j 1 M 20 20 m 60 20 l 60 60 l S");
    check(limited.at(61, 81) > 240, "join: miter limit falls back to bevel");
}

void test_pattern_extra() {
    // PaintType 2（未着色图案）：tile 内容不带颜色，用 scn 的数值（红）着色。
    pdf_fixture::Writer w;
    const int catalog = w.add("<< /Type /Catalog /Pages 2 0 R >>");
    w.add("<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 100 100] >>");
    w.add("<< /Type /Page /Parent 2 0 R /Contents 5 0 R /Resources << /Pattern << /P2 4 0 R >> >> >>");
    w.add_stream("/Type /Pattern /PatternType 1 /PaintType 2 /TilingType 1 /BBox [0 0 1 1] "
                 "/XStep 2 /YStep 2 /Resources << >>",
                 "0 0 1 1 re f");
    w.add_stream("", "/Pattern cs 1 0 0 /P2 scn 0 0 20 20 re f");
    w.set_root(catalog);
    auto doc = open_pdf(w.build());
    Img img;
    check(doc && doc->render_band(0, 100, 100, 0, 100, img.px), "pattern_p2: render ok");
    img.w = img.h = 100;
    const int i_on = (static_cast<size_t>(99) * 100 + 0) * 4;
    const int i_off = (static_cast<size_t>(99) * 100 + 1) * 4;
    check(img.px[i_on] > 200 && img.px[i_on + 1] < 80, "pattern_p2: tile painted with scn color");
    check(img.px[i_off] > 240 && img.px[i_off + 1] > 240, "pattern_p2: gap stays white");

    // PatternType 2（阴影图案）：轴向黑白渐变按路径裁剪（只填 [0,0,50,100]）。
    pdf_fixture::Writer w2;
    const int cat2 = w2.add("<< /Type /Catalog /Pages 2 0 R >>");
    w2.add("<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 100 100] >>");
    w2.add("<< /Type /Page /Parent 2 0 R /Contents 5 0 R /Resources << /Pattern << /P3 4 0 R >> >> >>");
    w2.add("<< /Type /Pattern /PatternType 2 /Shading 6 0 R /Matrix [1 0 0 1 0 0] >>");
    w2.add_stream("", "/Pattern cs /P3 scn 0 0 50 100 re f");
    w2.add("<< /ShadingType 2 /ColorSpace /DeviceRGB /Coords [0 0 100 0] /Extend [true true] "
           "/Function << /FunctionType 2 /Domain [0 1] /C0 [0 0 0] /C1 [1 1 1] /N 1 >> >>");
    w2.set_root(cat2);
    auto doc2 = open_pdf(w2.build());
    Img img2;
    check(doc2 && doc2->render_band(0, 100, 100, 0, 100, img2.px), "shading_pat: render ok");
    img2.w = img2.h = 100;
    const int mid = img2.at(25, 50);
    check(img2.at(75, 50) > 240, "shading_pat: outside the path stays white");
}

void test_pattern_stroke() {
    // 图案描边：2 宽水平线用红色 1x1 / XStep 2 的平铺图案描边，只在线宽范围内出现红块。
    pdf_fixture::Writer w;
    const int catalog = w.add("<< /Type /Catalog /Pages 2 0 R >>");
    w.add("<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 100 100] >>");
    w.add("<< /Type /Page /Parent 2 0 R /Contents 5 0 R /Resources << /Pattern << /P1 4 0 R >> >> >>");
    w.add_stream("/Type /Pattern /PatternType 1 /PaintType 1 /TilingType 1 /BBox [0 0 1 1] "
                 "/XStep 2 /YStep 2 /Resources << >>",
                 "1 0 0 rg 0 0 1 1 re f");
    w.add_stream("", "2 w /Pattern cs /P1 SCN 20 50 m 80 50 l S");
    w.set_root(catalog);
    auto doc = open_pdf(w.build());
    Img img;
    check(doc && doc->render_band(0, 100, 100, 0, 100, img.px), "stroke_pat: render ok");
    img.w = img.h = 100;
    const int on = (static_cast<size_t>(49) * 100 + 20) * 4;   // 页 (20.5,50.5)：tile 内且在线宽内
    const int gap = (static_cast<size_t>(49) * 100 + 21) * 4;  // 页 (21.5,50.5)：tile 间隔
    const int above = (static_cast<size_t>(40) * 100 + 20) * 4; // 页 (20.5,59.5)：线宽之外
    check(img.px[on] > 200 && img.px[on + 1] < 80, "stroke_pat: tile painted inside the stroke");
    check(img.px[gap] > 240 && img.px[gap + 1] > 240, "stroke_pat: tile gap stays white");
    check(img.px[above] > 240 && img.px[above + 1] > 240,
          "stroke_pat: outside the stroke region stays white");
}

std::string build_form_and_fill() {
    pdf_fixture::Writer w;
    const int catalog = w.add("<< /Type /Catalog /Pages 2 0 R >>");
    w.add("<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 100 100] >>");
    w.add("<< /Type /Page /Parent 2 0 R /Contents 4 0 R /Resources << /XObject << /Fm 5 0 R >> >> >>");
    w.add_stream("", "q /Fm Do Q 0 0 100 100 re f");
    w.add_stream("/Type /XObject /Subtype /Form /BBox [10 10 40 40] /Resources << >>",
                 "0 g 0 0 100 100 re f");
    w.set_root(catalog);
    return w.build();
}

void test_form_bbox_clip() {
    // Form 的 /BBox 作为裁剪：外观内容画满 100x100，但 BBox [10 10 40 40] 之外必须留白。
    pdf_fixture::Writer w;
    const int catalog = w.add("<< /Type /Catalog /Pages 2 0 R >>");
    w.add("<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 100 100] >>");
    w.add("<< /Type /Page /Parent 2 0 R /Contents 4 0 R /Resources << /XObject << /Fm 5 0 R >> >> >>");
    w.add_stream("", "/Fm Do");
    w.add_stream("/Type /XObject /Subtype /Form /BBox [10 10 40 40] /Resources << >>",
                 "0 g 0 0 100 100 re f");
    w.set_root(catalog);
    auto doc = open_pdf(w.build());
    Img img;
    check(doc && doc->render_band(0, 100, 100, 0, 100, img.px), "form_bbox: render ok");
    img.w = img.h = 100;
    check(img.at(25, 75) < 60, "form_bbox: inside BBox is painted");
    check(img.at(60, 60) > 240, "form_bbox: outside BBox is clipped away");
    // BBox 裁剪只在 Form 内生效：之后的页内容不受影响。
    auto doc2 = open_pdf(build_form_and_fill());
    Img img2;
    check(doc2 && doc2->render_band(0, 100, 100, 0, 100, img2.px), "form_bbox: restore render ok");
    img2.w = img2.h = 100;
    check(img2.at(60, 60) < 60, "form_bbox: page content after the form is not clipped");
}

void test_page_links() {
    // 链接注解：URI 动作、/Dest 页跳转、命名目标（Catalog /Dests）三种。
    pdf_fixture::Writer w;
    const int catalog = w.add("<< /Type /Catalog /Pages 2 0 R /Dests << /chap1 [3 0 R /Fit] >> >>");
    w.add("<< /Type /Pages /Kids [3 0 R] /Count 1 /MediaBox [0 0 100 100] >>");
    w.add("<< /Type /Page /Parent 2 0 R /Contents 4 0 R /Annots [5 0 R 6 0 R 7 0 R 8 0 R] >>");
    w.add_stream("", " ");
    w.add("<< /Type /Annot /Subtype /Link /Rect [10 10 50 30] "
          "/A << /S /URI /URI (https://example.com/x) >> >>");
    w.add("<< /Type /Annot /Subtype /Link /Rect [10 40 50 60] /Dest [3 0 R /Fit] >>");
    w.add("<< /Type /Annot /Subtype /Link /Rect [10 70 50 90] /Dest /chap1 >>");
    w.add("<< /Type /Annot /Subtype /Text /Rect [60 60 80 80] >>");
    w.set_root(catalog);
    auto doc = open_pdf(w.build());
    check(static_cast<bool>(doc), "links: open ok");
    if (!doc) return;
    const std::vector<pdfdoc::PDFLink> links = doc->page_links(0);
    check(links.size() == 3, "links: three link annotations collected");
    if (links.size() == 3) {
        check(links[0].uri == "https://example.com/x", "links: URI action decoded");
        check(links[0].x0 == 10.f && links[0].y0 == 10.f && links[0].x1 == 50.f && links[0].y1 == 30.f,
              "links: rect copied");
        check(links[1].uri.empty() && links[1].target_page == 0, "links: /Dest array resolves to page");
        check(links[2].target_page == 0, "links: named destination resolves via Catalog /Dests");
    }
    check(doc->page_links(5).empty(), "links: out-of-range page gives empty list");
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
    test_text();
    test_image_rgb();
    test_image_decode_and_limit();
    test_inline_image();
    test_form_xobject();
    test_path_ctm();
    test_alpha();
    test_shading();
    test_image_smask_cycle();
    test_cache_limits();
    test_image_cap_zero();
    test_image_devicen_cap();
    test_extreme_coords();
    test_interpret_budget();
    test_cache_zero_contract();
    test_image_mask();
    test_color_operators();
    test_type3_font();
    test_annot_appearance();
    test_tiling_pattern();
    test_dashed_stroke();
    test_shading_extra_functions();
    test_clip_path_shape();
    test_clip_restore();
    test_line_caps_joins();
    test_pattern_extra();
    test_pattern_stroke();
    test_form_bbox_clip();
    test_page_links();
    test_bad_args();
    std::printf("pdf_raster: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
