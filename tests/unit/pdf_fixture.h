#ifndef PDF_FIXTURE_H
#define PDF_FIXTURE_H

// pdf_fixture.h —— 测试专用 PDF 夹具生成器（不参与生产构建）
//
// 目的：C13 要求仓库里不放第三方 PDF 语料；PDF 解析库的 ctest 夹具全部在运行时由
// 本文件字节级拼出来。M0 提供经典 xref 的最小写出器；后续里程碑会在这里扩展
// xref 流 / 对象流 / 加密 / 损坏注入 等变体。
//
// 用法：
//   pdf_fixture::Writer w;                 // 自动写头 %PDF-1.7
//   int page = w.add("<< /Type /Page ... >>");
//   ...
//   std::string bytes = w.build();         // 写出对象 + xref + trailer + startxref

#include <cstddef>
#include <cstdio>
#include <string>
#include <vector>

namespace pdf_fixture {

class Writer {
 public:
    // 头 + 二进制注释行（PDF 规范要求头部之后一行 4 个 >=128 的字节）
    Writer() { out_ = "%PDF-1.7\n%\xE2\xE3\xCF\xD3\n"; }

    // 追加一个对象（对象号 = 下一个），返回对象号。
    int add(const std::string& body) {
        const int num = next_++;
        objects_.push_back(Object{num, body});
        return num;
    }

    // 追加一个流对象：body 是字典条目（不含 /Length），data 是原始字节。
    // 返回对象号。
    int add_stream(const std::string& dict_entries, const std::string& data) {
        std::string body = "<< " + dict_entries + " /Length " + std::to_string(data.size()) + " >>\nstream\n";
        body += data;
        body += "\nendstream";
        return add(body);
    }

    void set_root(int num) { root_ = num; }
    void set_info(int num) { info_ = num; }

    int object_count() const { return next_ - 1; }

    // 经典 xref 表 + trailer + startxref。
    std::string build() const {
        std::string out = out_;
        std::vector<std::size_t> offsets(static_cast<std::size_t>(next_), 0);
        for (const Object& o : objects_) {
            offsets[static_cast<std::size_t>(o.num)] = out.size();
            out += std::to_string(o.num) + " 0 obj\n";
            out += o.body;
            out += "\nendobj\n";
        }
        const std::size_t xref_off = out.size();
        const int size = next_;
        out += "xref\n0 " + std::to_string(size) + "\n";
        out += "0000000000 65535 f \n";
        for (int i = 1; i < size; ++i) {
            char line[32];
            std::snprintf(line, sizeof(line), "%010zu 00000 n \n", offsets[static_cast<std::size_t>(i)]);
            out += line;
        }
        out += "trailer\n<< /Size " + std::to_string(size);
        if (root_ > 0) out += " /Root " + std::to_string(root_) + " 0 R";
        if (info_ > 0) out += " /Info " + std::to_string(info_) + " 0 R";
        out += " >>\nstartxref\n" + std::to_string(xref_off) + "\n%%EOF\n";
        return out;
    }

    // 把 build() 的结果写到磁盘（测试临时目录；调用方负责目录存在与清理）。
    static bool write_file(const std::string& path, const std::string& bytes) {
        std::FILE* f = std::fopen(path.c_str(), "wb");
        if (!f) return false;
        const bool ok = std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
        std::fclose(f);
        return ok;
    }

 private:
    struct Object {
        int num;
        std::string body;
    };

    std::string out_;
    std::vector<Object> objects_;
    int next_ = 1;
    int root_ = 0;
    int info_ = 0;
};

// 最常用的最小页文档：1 页，内容流只含一个空内容的文本块。
inline std::string minimal_one_page_pdf() {
    Writer w;
    const int catalog = w.add("<< /Type /Catalog /Pages 2 0 R >>");
    const int pages = w.add("<< /Type /Pages /Kids [3 0 R] /Count 1 >>");
    const int page = w.add("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] "
                           "/Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R >>");
    w.add_stream("", "BT /F1 24 Tf 72 720 Td (Hello, PDF!) Tj ET");
    w.add("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>");
    w.set_root(catalog);
    (void)pages;
    (void)page;
    return w.build();
}

}  // namespace pdf_fixture

#endif  // PDF_FIXTURE_H
