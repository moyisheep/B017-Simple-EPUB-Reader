// test_pdf_objects —— pdfdoc 库 M1：对象语法、xref（表/流/Prev/对象流）、过滤器、修复。
//
// 判据全部为确定性数值/文本/计数（C30）：无计时、无截图。
// 覆盖：
//   1. 经典 xref + 解析器读对象（Catalog/Page/内容流）、stream 描述与解码；
//   2. 打开读字节计数（≤ 64 KB，线性小文件）；
//   3. 增量更新 /Prev：同名对象取新值、旧对象仍可读；
//   4. xref 流（/Type /XRef）；
//   5. 对象流（/ObjStm）：类型 2 条目 → 成员解析；
//   6. 过滤器：Flate、LZW、ASCIIHex、ASCII85、RunLength、PNG/TIFF predictor；
//   7. 坏 startxref 的修复扫描（repaired()==true 且对象可读）。
#include "../../src/Book/PDFDocument.h"
#include "../../src/Book/PDFFilter.h"
#include "../../src/Book/PDFLexer.h"
#include "../../src/Book/PDFObject.h"
#include "../../src/Book/PDFResolver.h"
#include "../../src/Book/PDFXref.h"
#include "pdf_fixture.h"

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <miniz/miniz.h>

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

// 内存字节源 + 读计数
class MemSource : public pdfdoc::PDFSource {
 public:
    explicit MemSource(std::string bytes) : bytes_(std::move(bytes)) {}
    uint64_t size() const override { return bytes_.size(); }
    bool read_at(uint64_t off, void* out, size_t n) const override {
        if (off > bytes_.size() || n > bytes_.size() - off) return false;
        std::memcpy(out, bytes_.data() + off, n);
        reads += 1;
        read_bytes += n;
        return true;
    }
    std::string bytes_;
    mutable uint64_t reads = 0;
    mutable uint64_t read_bytes = 0;
};

std::shared_ptr<MemSource> make_source(const std::string& bytes) {
    return std::make_shared<MemSource>(bytes);
}

bool load_xref(const std::string& bytes, pdfdoc::PDFXref& xref, std::string& err) {
    auto src = make_source(bytes);
    return xref.load(*src, &err);
}

// 把 bytes 用 miniz 压缩成 zlib 流
std::string zlib_compress(const std::string& in) {
    mz_ulong bound = mz_compressBound(static_cast<mz_ulong>(in.size()));
    std::string out;
    out.resize(bound);
    mz_ulong n = bound;
    const int rc = mz_compress(reinterpret_cast<unsigned char*>(&out[0]), &n,
                               reinterpret_cast<const unsigned char*>(in.data()),
                               static_cast<mz_ulong>(in.size()));
    if (rc != MZ_OK) return std::string();
    out.resize(n);
    return out;
}

// 最小 LZW 编码器：只发字面码（9 bit MSB 先），不构造字典
std::string lzw_encode_literals(const std::string& in) {
    std::vector<int> codes;
    codes.push_back(256);
    for (unsigned char c : in) codes.push_back(static_cast<int>(c));
    codes.push_back(257);
    std::string out;
    unsigned int bitbuf = 0;
    int bits = 0;
    for (int code : codes) {
        bitbuf = (bitbuf << 9) | static_cast<unsigned int>(code);
        bits += 9;
        while (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((bitbuf >> bits) & 0xff));
        }
    }
    if (bits > 0) out.push_back(static_cast<char>((bitbuf << (8 - bits)) & 0xff));
    return out;
}

}  // namespace

int main() {
    // ---- 1. 经典 xref：对象可解析、流描述正确、流内容可解 ----
    {
        const std::string pdf = pdf_fixture::minimal_one_page_pdf();
        auto src = make_source(pdf);
        pdfdoc::PDFXref xref;
        std::string err;
        check(xref.load(*src, &err), "classic xref loads");
        check(!xref.repaired(), "classic xref not repaired");
        const pdfdoc::PDFXrefEntry* e1 = xref.find(1);
        check(e1 && e1->kind == pdfdoc::PDFXrefEntry::Kind::Offset, "object 1 is an offset entry");

        auto resolver = std::make_shared<pdfdoc::PDFResolver>(src, xref, 32u << 20);
        auto cat = resolver->get(1);
        check(cat && cat->is_dict(), "catalog resolves");
        check(cat && cat->name_of("Type") == "Catalog", "catalog /Type is Catalog");
        const pdfdoc::PDFValue* pages_ref = cat ? cat->find("Pages") : nullptr;
        check(pages_ref && pages_ref->is_ref() && pages_ref->i == 2 && pages_ref->g == 0,
              "catalog /Pages is 2 0 R");

        auto pages = resolver->get(2);
        check(pages && pages->name_of("Type") == "Pages", "pages node resolves");
        const pdfdoc::PDFValue* kids = pages ? pages->find("Kids") : nullptr;
        check(kids && kids->is_array() && kids->arr.size() == 1 && kids->arr[0].is_ref() &&
                  kids->arr[0].i == 3,
              "pages /Kids = [3 0 R]");

        auto page = resolver->get(3);
        check(page && page->name_of("Type") == "Page", "page resolves");
        const pdfdoc::PDFValue* mb = page ? page->find("MediaBox") : nullptr;
        check(mb && mb->is_array() && mb->arr.size() == 4 && mb->arr[2].to_int() == 612 &&
                  mb->arr[3].to_int() == 792,
              "page /MediaBox = [0 0 612 792]");

        auto contents = resolver->get(4);
        check(contents && contents->is_stream(), "contents is a stream");
        check(contents && contents->stream_offset > 0 && contents->stream_length > 0,
              "stream descriptor has offset and length");
        std::vector<uint8_t> decoded;
        std::string stopped;
        check(resolver->decode_stream(*contents, decoded, &stopped, &err), "content stream decodes");
        const std::string text(decoded.begin(), decoded.end());
        check(text.find("Hello, PDF!") != std::string::npos, "content stream carries Hello, PDF!");

        auto font = resolver->get(5);
        check(font && font->name_of("Subtype") == "Type1" && font->name_of("BaseFont") == "Helvetica",
              "font object resolves");

        // ---- 2. 读字节/对象计数 ----
        auto resolver2 = std::make_shared<pdfdoc::PDFResolver>(src, xref, 32u << 20);
        (void)resolver2->get(1);
        const auto st = resolver2->stats();
        check(st.objects_parsed == 1, "opening the catalog parses exactly one object");
        check(st.read_bytes <= 65536, "resolving the catalog reads <= 64 KB");
    }

    // ---- 3. 增量更新 /Prev：同名对象新值覆盖旧值，旧对象仍可读 ----
    {
        const std::string base = pdf_fixture::minimal_one_page_pdf();
        const std::string updated = pdf_fixture::append_incremental_update(
            base, 1, "<< /Type /Catalog /Pages 2 0 R /Extra 42 >>", 6, 1);
        auto src = make_source(updated);
        pdfdoc::PDFXref xref;
        std::string err;
        check(xref.load(*src, &err), "incremental xref loads");
        auto resolver = std::make_shared<pdfdoc::PDFResolver>(src, xref, 32u << 20);
        auto cat = resolver->get(1);
        const pdfdoc::PDFValue* extra = cat ? cat->find("Extra") : nullptr;
        check(extra && extra->is_int() && extra->i == 42, "newest revision overrides catalog");
        auto page = resolver->get(3);
        check(page && page->name_of("Type") == "Page", "untouched older object still resolves");
    }

    // ---- 4. xref 流 ----
    {
        pdf_fixture::Writer w;
        const int catalog = w.add("<< /Type /Catalog /Pages 2 0 R >>");
        w.add("<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
        w.add("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Contents 4 0 R >>");
        w.add_stream("", "BT (xref-stream) Tj ET");
        w.set_root(catalog);
        const std::string pdf = w.build_xref_stream();
        auto src = make_source(pdf);
        pdfdoc::PDFXref xref;
        std::string err;
        check(xref.load(*src, &err), "xref stream loads");
        const pdfdoc::PDFXrefEntry* e1 = xref.find(1);
        check(e1 && e1->kind == pdfdoc::PDFXrefEntry::Kind::Offset, "xref stream entry is offset type");
        auto resolver = std::make_shared<pdfdoc::PDFResolver>(src, xref, 32u << 20);
        auto contents = resolver->get(4);
        check(contents && contents->is_stream(), "xref-stream doc: contents stream resolves");
        std::vector<uint8_t> decoded;
        std::string stopped;
        check(resolver->decode_stream(*contents, decoded, &stopped, &err), "xref-stream doc: stream decodes");
        const std::string text(decoded.begin(), decoded.end());
        check(text.find("xref-stream") != std::string::npos, "xref-stream doc: text intact");
    }

    // ---- 5. 对象流（/ObjStm）----
    {
        pdf_fixture::Writer w;
        const int catalog = w.add("<< /Type /Catalog /Pages 2 0 R /Note (in-objstm) >>");
        w.add("<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
        w.add("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 200] /Contents 4 0 R >>");
        w.add_stream("", "BT (objstm) Tj ET");
        w.set_root(catalog);
        const std::string pdf = w.build_xref_stream({1, 2});
        auto src = make_source(pdf);
        pdfdoc::PDFXref xref;
        std::string err;
        check(xref.load(*src, &err), "objstm xref loads");
        const pdfdoc::PDFXrefEntry* e1 = xref.find(1);
        check(e1 && e1->kind == pdfdoc::PDFXrefEntry::Kind::InObjStm && e1->index == 0,
              "object 1 is compressed entry idx 0");
        const pdfdoc::PDFXrefEntry* e2 = xref.find(2);
        check(e2 && e2->kind == pdfdoc::PDFXrefEntry::Kind::InObjStm && e2->index == 1,
              "object 2 is compressed entry idx 1");
        auto resolver = std::make_shared<pdfdoc::PDFResolver>(src, xref, 32u << 20);
        auto cat = resolver->get(1);
        const pdfdoc::PDFValue* note = cat ? cat->find("Note") : nullptr;
        check(cat && cat->name_of("Type") == "Catalog" && note && note->is_string() &&
                  note->s == "in-objstm",
              "objstm member catalog resolves with string value");
        auto pages = resolver->get(2);
        check(pages && pages->name_of("Type") == "Pages", "objstm member pages resolves");
        auto page = resolver->get(3);
        check(page && page->name_of("Type") == "Page", "top-level page still resolves");
    }

    // ---- 6. 过滤器 ----
    {
        const std::string plain = "Hello, PDF filters! Hello, PDF filters!";
        pdfdoc::PDFFilterLimits lim;

        // Flate
        const std::string z = zlib_compress(plain);
        std::vector<uint8_t> out;
        std::string err;
        check(!z.empty() && pdfdoc::pdf_flate_decode(reinterpret_cast<const uint8_t*>(z.data()), z.size(),
                                                     out, lim, &err),
              "flate decodes");
        check(std::string(out.begin(), out.end()) == plain, "flate roundtrip matches");

        // LZW（字面码）
        const std::string lz = lzw_encode_literals(plain);
        check(pdfdoc::pdf_lzw_decode(reinterpret_cast<const uint8_t*>(lz.data()), lz.size(), out, lim, 1, &err),
              "lzw decodes");
        check(std::string(out.begin(), out.end()) == plain, "lzw roundtrip matches");

        // ASCIIHex
        const std::string ah = "48656C6C6F>";
        check(pdfdoc::pdf_ascii_hex_decode(reinterpret_cast<const uint8_t*>(ah.data()), ah.size(), out, &err),
              "asciihex decodes");
        check(std::string(out.begin(), out.end()) == "Hello", "asciihex value");

        // ASCII85
        const std::string a8 = "87cURDZ~>";
        check(pdfdoc::pdf_ascii85_decode(reinterpret_cast<const uint8_t*>(a8.data()), a8.size(), out, &err),
              "ascii85 decodes");
        check(std::string(out.begin(), out.end()) == "Hello", "ascii85 value");

        // RunLength（literal 5 字节 + 重复 4 个 'A'）
        const std::string rl = std::string("\x04Hello\xFD" "A\x80", 9);
        check(pdfdoc::pdf_run_length_decode(reinterpret_cast<const uint8_t*>(rl.data()), rl.size(), out, lim, &err),
              "runlength decodes");
        check(std::string(out.begin(), out.end()) == "HelloAAAA", "runlength value");

        // PNG predictor 12：columns=2，第一行 filter=1(Sub)
        {
            std::vector<uint8_t> data = {1, 10, 5};  // Sub: [10, 15]
            pdfdoc::PDFValue parms = pdfdoc::PDFValue::make_dict();
            parms.dict["Predictor"] = pdfdoc::PDFValue::make_int(12);
            parms.dict["Columns"] = pdfdoc::PDFValue::make_int(2);
            parms.dict["Colors"] = pdfdoc::PDFValue::make_int(1);
            parms.dict["BitsPerComponent"] = pdfdoc::PDFValue::make_int(8);
            check(pdfdoc::pdf_apply_predictor(&parms, data, &err), "png predictor applies");
            check(data.size() == 2 && data[0] == 10 && data[1] == 15, "png sub predictor values");

            std::vector<uint8_t> data2 = {10, 5};  // TIFF 2: [10, 15]
            pdfdoc::PDFValue tparms = pdfdoc::PDFValue::make_dict();
            tparms.dict["Predictor"] = pdfdoc::PDFValue::make_int(2);
            tparms.dict["Columns"] = pdfdoc::PDFValue::make_int(2);
            check(pdfdoc::pdf_apply_predictor(&tparms, data2, &err), "tiff predictor applies");
            check(data2.size() == 2 && data2[0] == 10 && data2[1] == 15, "tiff predictor values");
        }

        // filter 链：ASCIIHex → Flate
        {
            const std::string z2 = zlib_compress("chain");
            std::string hex;
            for (unsigned char c : z2) {
                char buf[4];
                std::snprintf(buf, sizeof(buf), "%02X", c);
                hex += buf;
            }
            hex += ">";
            std::vector<uint8_t> data(hex.begin(), hex.end());
            std::vector<std::string> names = {"ASCIIHexDecode", "FlateDecode"};
            std::vector<const pdfdoc::PDFValue*> parms(2, nullptr);
            check(pdfdoc::pdf_decode_filters(names, parms, data, lim, nullptr, &err), "filter chain decodes");
            check(std::string(data.begin(), data.end()) == "chain", "filter chain value");
        }
    }

    // ---- 7. 坏 startxref 修复 ----
    {
        std::string pdf = pdf_fixture::minimal_one_page_pdf();
        // 把 startxref 的数字改成 0（无效）
        const std::size_t p = pdf.rfind("startxref");
        const std::size_t q = pdf.find_first_of("0123456789", p);
        const std::size_t r = pdf.find_first_not_of("0123456789", q);
        pdf.replace(q, r - q, "0");
        auto src = make_source(pdf);
        pdfdoc::PDFXref xref;
        std::string err;
        const bool ok = xref.load(*src, &err);
        check(ok && xref.repaired(), "broken startxref triggers repair scan");
        auto resolver = std::make_shared<pdfdoc::PDFResolver>(src, xref, 32u << 20);
        auto contents = resolver->get(4);
        check(contents && contents->is_stream(), "repaired xref resolves content stream");
        const pdfdoc::PDFXrefEntry* e5 = xref.find(5);
        check(e5 != nullptr, "repaired xref has object 5");
    }

    std::printf("test_pdf_objects: pass=%d fail=%d\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
