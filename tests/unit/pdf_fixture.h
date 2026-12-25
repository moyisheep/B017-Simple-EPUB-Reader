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

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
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


    // ---- xref 流版：对象号在 `objstm_objs` 里的打包进一个对象流（类型 2），其余为类型 1。
    // 流不压缩（/Filter 的覆盖在 PDFFilter 单测里另测）。
    std::string build_xref_stream(const std::vector<int>& objstm_objs = {}) const {
        std::map<int, std::string> body;
        for (const Object& o : objects_) body[o.num] = o.body;
        int next_num = next_;
        int objstm_num = 0;
        std::string objstm_data;
        int objstm_first = 0;
        std::map<int, int> compressed;  // objnum -> 对象流内序号
        if (!objstm_objs.empty()) {
            std::vector<int> nums = objstm_objs;
            std::sort(nums.begin(), nums.end());
            nums.erase(std::unique(nums.begin(), nums.end()), nums.end());
            std::string header;
            std::string data;
            int idx = 0;
            for (int n : nums) {
                if (!body.count(n)) continue;
                header += std::to_string(n) + " " + std::to_string(data.size()) + " ";
                data += body[n] + "\n";
                compressed[n] = idx++;
            }
            objstm_first = static_cast<int>(header.size());
            objstm_data = header + data;
            objstm_num = next_num++;
        }
        const int xref_num = next_num++;
        const int size = next_num;
        std::string out = out_;
        std::vector<std::size_t> offsets(static_cast<std::size_t>(size), 0);
        for (const auto& kv : body) {
            if (compressed.count(kv.first)) continue;
            offsets[static_cast<std::size_t>(kv.first)] = out.size();
            out += std::to_string(kv.first) + " 0 obj\n" + kv.second + "\nendobj\n";
        }
        if (objstm_num != 0) {
            offsets[static_cast<std::size_t>(objstm_num)] = out.size();
            out += std::to_string(objstm_num) + " 0 obj\n<< /Type /ObjStm /N " +
                   std::to_string(compressed.size()) + " /First " + std::to_string(objstm_first) +
                   " /Length " + std::to_string(objstm_data.size()) + " >>\nstream\n" +
                   objstm_data + "\nendstream\nendobj\n";
        }
        offsets[static_cast<std::size_t>(xref_num)] = out.size();
        // xref 流条目：/W [1 4 2]
        std::string raw;
        auto put = [&raw](uint8_t type, uint64_t f2, uint64_t f3) {
            raw.push_back(static_cast<char>(type));
            raw.push_back(static_cast<char>((f2 >> 24) & 0xff));
            raw.push_back(static_cast<char>((f2 >> 16) & 0xff));
            raw.push_back(static_cast<char>((f2 >> 8) & 0xff));
            raw.push_back(static_cast<char>(f2 & 0xff));
            raw.push_back(static_cast<char>((f3 >> 8) & 0xff));
            raw.push_back(static_cast<char>(f3 & 0xff));
        };
        put(0, 0, 65535);
        for (int i = 1; i < size; ++i) {
            if (i == xref_num) {
                put(1, offsets[static_cast<std::size_t>(i)], 0);
            } else if (compressed.count(i)) {
                put(2, static_cast<uint64_t>(objstm_num), static_cast<uint64_t>(compressed[i]));
            } else {
                put(1, offsets[static_cast<std::size_t>(i)], 0);
            }
        }
        std::string dict = "<< /Type /XRef /Size " + std::to_string(size) + " /W [1 4 2]";
        if (root_ > 0) dict += " /Root " + std::to_string(root_) + " 0 R";
        if (info_ > 0) dict += " /Info " + std::to_string(info_) + " 0 R";
        dict += " /Length " + std::to_string(raw.size()) + " >>";
        out += std::to_string(xref_num) + " 0 obj\n" + dict + "\nstream\n" + raw + "\nendstream\nendobj\n";
        out += "startxref\n" + std::to_string(offsets[static_cast<std::size_t>(xref_num)]) + "\n%%EOF\n";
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


// 取最后一个 "startxref" 后面的数字（读 xref 起始偏移）。
inline std::size_t last_startxref(const std::string& pdf) {
    const std::size_t p = pdf.rfind("startxref");
    if (p == std::string::npos) return 0;
    std::size_t q = p + 9;
    while (q < pdf.size() && (pdf[q] == ' ' || pdf[q] == '\r' || pdf[q] == '\n' || pdf[q] == '\t')) ++q;
    return static_cast<std::size_t>(std::strtoull(pdf.c_str() + q, nullptr, 10));
}

// 在 base 之后追加一个增量更新：替换 objnum 的内容 + 新 xref 段（/Prev 指回旧 xref）。
inline std::string append_incremental_update(const std::string& base, int objnum,
                                             const std::string& new_body, int size, int root_num) {
    std::string out = base;
    if (!out.empty() && out.back() != '\n') out += "\n";
    const std::size_t prev = last_startxref(base);
    const std::size_t obj_off = out.size();
    out += std::to_string(objnum) + " 0 obj\n" + new_body + "\nendobj\n";
    const std::size_t xref_off = out.size();
    char line[40];
    out += "xref\n" + std::to_string(objnum) + " 1\n";
    std::snprintf(line, sizeof(line), "%010zu 00000 n \n", obj_off);
    out += line;
    out += "trailer\n<< /Size " + std::to_string(size) + " /Root " + std::to_string(root_num) +
           " 0 R /Prev " + std::to_string(prev) + " >>\nstartxref\n" + std::to_string(xref_off) +
           "\n%%EOF\n";
    return out;
}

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
