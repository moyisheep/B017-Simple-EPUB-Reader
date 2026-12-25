// test_pdf_doc —— pdfdoc 库 M2：文档结构（Catalog / 页树继承 / 页几何 / Outlines / 元数据 / 错误码）。
//
// 判据全部为文本/数值（C30）；每个断言都对应一条可失败的期望。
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

std::shared_ptr<pdfdoc::PDFDocument> open_pdf(const std::string& bytes, std::string* err = nullptr) {
    return pdfdoc::PDFDocument::open(std::make_shared<MemSource>(bytes), pdfdoc::PDFOptions{}, err);
}

// 带页树（3 层、继承 MediaBox/Rotate、CropBox）、大纲（含 GoTo 动作与命名目标）、Info 的夹具。
std::string build_doc(bool with_info = true) {
    pdf_fixture::Writer w;
    // 对象号由 Writer 的 add 顺序决定：1..14。
    const int catalog = w.add("<< /Type /Catalog /Pages 2 0 R /Outlines 8 0 R "
                              "/Names << /Dests 13 0 R >> >>");                              // 1
    w.add("<< /Type /Pages /Kids [6 0 R 7 0 R] /Count 3 /MediaBox [0 0 612 792] >>");        // 2
    w.add("<< /Type /Page /Parent 5 0 R /CropBox [0 0 200 100] >>");                          // 3
    w.add("<< /Type /Page /Parent 6 0 R >>");                                                  // 4
    w.add("<< /Type /Pages /Kids [3 0 R] /Count 1 >>");                                       // 5
    w.add("<< /Type /Pages /Kids [5 0 R 4 0 R] /Count 2 /Rotate 90 >>");                      // 6
    w.add("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 400] >>");                         // 7
    w.add("<< /Type /Outlines /First 9 0 R /Last 12 0 R /Count 4 >>");                        // 8
    w.add("<< /Title (Chapter 1) /Parent 8 0 R /Next 11 0 R /Dest [3 0 R /Fit] /First 10 0 R /Last 10 0 R /Count 1 >>");  // 9
    w.add("<< /Title (Section 1.1) /Parent 9 0 R /Dest [4 0 R /Fit] >>");                     // 10
    w.add("<< /Title (Chapter 2) /Parent 8 0 R /Next 12 0 R /A << /S /GoTo /D [7 0 R /Fit] >> >>");  // 11
    w.add("<< /Title (Appendix) /Parent 8 0 R /Dest (chap2) >>");                             // 12
    w.add("<< /Names [(chap2) [7 0 R /Fit]] >>");                                              // 13
    if (with_info) {
        w.add("<< /Title <FEFF4F60597D> /Author (Alice) >>");  // 14
        w.set_info(14);
    }
    w.set_root(catalog);
    return w.build();
}

}  // namespace

int main() {
    // ---- 1. 打开 + 页数 + 页几何（继承/裁剪/旋转） ----
    {
        std::string err;
        auto doc = open_pdf(build_doc(), &err);
        check(doc != nullptr, "document opens");
        if (doc) {
            check(doc->status() == pdfdoc::PDFStatus::Ok, "status is Ok");
            check(doc->page_count() == 3, "page count is 3");
            check(doc->format_version() == "1.7", "format version parsed from header");
            check(!doc->encrypted(), "no /Encrypt => encrypted() false");

            const pdfdoc::PDFPageSize s0 = doc->page_size(0);
            check(s0.width_pt == 200.0 && s0.height_pt == 100.0, "page 0 uses CropBox 200x100");
            check(s0.rotate == 90, "page 0 inherits Rotate 90");

            const pdfdoc::PDFPageSize s1 = doc->page_size(1);
            check(s1.width_pt == 612.0 && s1.height_pt == 792.0, "page 1 inherits MediaBox 612x792");
            check(s1.rotate == 90, "page 1 inherits Rotate 90");

            const pdfdoc::PDFPageSize s2 = doc->page_size(2);
            check(s2.width_pt == 300.0 && s2.height_pt == 400.0 && s2.rotate == 0,
                  "page 2 uses own MediaBox 300x400, rotate 0");

            const pdfdoc::PDFPageSize bad = doc->page_size(99);
            check(bad.width_pt == 0.0 && bad.height_pt == 0.0, "out-of-range page_size is zero");

            // ---- 元数据 ----
            check(doc->title() == "\xE4\xBD\xA0\xE5\xA5\xBD", "UTF-16BE Title decodes to 你好");
            check(doc->author() == "Alice", "Author decodes");
        }
    }

    // ---- 2. Outlines（Dest 数组 / GoTo 动作 / 命名目标 / 层级） ----
    {
        auto doc = open_pdf(build_doc());
        check(doc != nullptr, "outline doc opens");
        if (doc) {
            const auto o = doc->outline();
            check(o.size() == 4, "outline has 4 items");
            if (o.size() == 4) {
                check(o[0].title == "Chapter 1" && o[0].depth == 0 && o[0].page == 0,
                      "outline[0] Chapter 1 depth 0 page 0");
                check(o[1].title == "Section 1.1" && o[1].depth == 1 && o[1].page == 1,
                      "outline[1] Section 1.1 depth 1 page 1");
                check(o[2].title == "Chapter 2" && o[2].depth == 0 && o[2].page == 2,
                      "outline[2] Chapter 2 depth 0 page 2 (GoTo action)");
                check(o[3].title == "Appendix" && o[3].depth == 0 && o[3].page == 2,
                      "outline[3] Appendix depth 0 page 2 (named dest)");
            }
        }
    }

    // ---- 3. 无 Info 时元数据为空 ----
    {
        auto doc = open_pdf(build_doc(false));
        check(doc != nullptr, "doc without Info opens");
        if (doc) {
            check(doc->title().empty(), "no Info => empty title");
            check(doc->author().empty(), "no Info => empty author");
        }
    }

    // ---- 4. 错误分类 ----
    {
        std::string err;
        auto bad = open_pdf("hello world, this is not a PDF", &err);
        check(bad == nullptr, "non-PDF does not open");
        check(err.find("PDF") != std::string::npos || err.find("header") != std::string::npos,
              "error detail mentions header");

        // 无 /Root
        pdf_fixture::Writer w;
        w.add("<< /Type /Catalog /Pages 2 0 R >>");
        w.add("<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
        w.add("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] >>");
        // 不 set_root
        pdfdoc::PDFStatus st = pdfdoc::PDFStatus::Ok;
        {
            std::string e;
            auto d = open_pdf(w.build(), &e);
            check(d == nullptr, "no /Root does not open");
            if (!d) {
                // 打开失败时拿不到 status()，用错误文本标定
                check(e.find("catalog") != std::string::npos || e.find("Root") != std::string::npos,
                      "no /Root error mentions catalog/Root");
            }
        }
        (void)st;

        // Catalog 无 /Pages
        pdf_fixture::Writer w2;
        const int cat = w2.add("<< /Type /Catalog >>");
        w2.set_root(cat);
        {
            std::string e;
            auto d = open_pdf(w2.build(), &e);
            check(d == nullptr, "catalog without /Pages does not open");
            check(e.find("Pages") != std::string::npos, "error detail mentions Pages");
        }
    }

    std::printf("test_pdf_doc: pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
