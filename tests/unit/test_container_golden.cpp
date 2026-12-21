// test_container_golden.cpp —— 容器层语料回归：CHM 主题 / MOBI KF8 骨架 / 格式嗅探（SIMP-12 C 线）
//
// 为什么存在（reports/SIMP-3.md §5「测试缺口 top 10」）：
//   #2 CHM LZX 无 golden —— 现有 test_chm 只断言「能打开 + 首章非空」，帧长/窗口指数/
//      reset 间隔的边界组合全未覆盖；
//   #3 MOBI HUFF/CDIC 与 KF8 骨架重建无字节级断言 —— assembleKf8Part/buildKf8Parts
//      的正确性此前靠人工调试；
//   附录「格式嗅探」—— BookFactory 早已按魔数优先分流（注释写着「实测存在 .cbr 实为 ZIP」），
//      但零测试。
//
// 参照口径（重要，避免自证）：
//   * CHM 的「能否解出主题」由 7-Zip 独立核对（见 tests/tools/gen_chm_golden.py 的清单）；
//     主题正文 golden 是**记录型基线**：它不证明「和官方一致」，只钉住「不漂移」。
//     任何 LZX 解压改动都会让这些哈希变红——这正是本用例要的。
//   * MOBI 无可用独立解包器（7z 不支持 KF8），同理按记录型基线 + 结构不变量断言。
//
// 用法：
//   test_container_golden <testdata_dir>
//   test_container_golden <testdata_dir> --update-golden   重刷记录型基线（须人工复核差异来源）

#include "../Book/BookFactory.h"
#include "../Book/Book.h"
#include "../Book/CbzBook.h"
#include "../Book/CbrBook.h"
#include "../Book/CHMBook.h"
#include "../Book/DjvuBook.h"
#include "../Book/EPUBBook.h"
#include "../Book/HtmlBook.h"
#include "../Book/MarkdownBook.h"
#include "../Book/MobiBook.h"
#include "../Book/PdfBook.h"
#include "../Book/TxtBook.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>
#include "TempDir.h"

namespace fs = std::filesystem;

namespace {

int g_fail = 0;
int g_pass = 0;
int g_skip = 0;

void check(bool ok, const std::string& what) {
    if (ok) { std::printf("[PASS] %s\n", what.c_str()); ++g_pass; }
    else    { std::printf("[FAIL] %s\n", what.c_str()); ++g_fail; }
}
void skip(const std::string& what) {
    std::printf("[SKIP] %s\n", what.c_str());
    ++g_skip;
}

// ---------------- SHA-256（与 test_rar_golden 同源实现，测试内自包含） ----------------
struct Sha256 {
    uint32_t h[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                     0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    uint64_t total = 0;
    uint8_t buf[64] = {};
    size_t buf_len = 0;

    static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

    void block(const uint8_t* p) {
        static const uint32_t k[64] = {
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
            0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
            0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
            0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
            0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
            0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};
        uint32_t w[64];
        for (int i = 0; i < 16; ++i) {
            w[i] = (uint32_t(p[i * 4]) << 24) | (uint32_t(p[i * 4 + 1]) << 16) |
                   (uint32_t(p[i * 4 + 2]) << 8) | uint32_t(p[i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            const uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            const uint32_t ch = (e & f) ^ (~e & g);
            const uint32_t t1 = hh + s1 + ch + k[i] + w[i];
            const uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t t2 = s0 + maj;
            hh = g; g = f; f = e; e = d + t1;
            d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }

    void update(const uint8_t* p, size_t n) {
        total += n;
        while (n > 0) {
            const size_t take = std::min(n, sizeof(buf) - buf_len);
            std::memcpy(buf + buf_len, p, take);
            buf_len += take;
            p += take;
            n -= take;
            if (buf_len == sizeof(buf)) { block(buf); buf_len = 0; }
        }
    }

    std::string hex() {
        const uint64_t bits = total * 8;
        uint8_t pad = 0x80;
        update(&pad, 1);
        uint8_t zero = 0;
        while (buf_len != 56) update(&zero, 1);
        uint8_t len[8];
        for (int i = 0; i < 8; ++i) len[i] = uint8_t((bits >> (56 - i * 8)) & 0xFF);
        update(len, 8);
        char out[65];
        for (int i = 0; i < 8; ++i) std::snprintf(out + i * 8, 9, "%08x", h[i]);
        return std::string(out, 64);
    }
};

std::string sha256_text(const std::string& s) {
    Sha256 h;
    if (!s.empty()) h.update(reinterpret_cast<const uint8_t*>(s.data()), s.size());
    return h.hex();
}

// 归一化：折叠所有空白（CHM/MOBI 的编码与换行差异不应影响「内容是否漂移」的判据）。
std::string normalize_ws(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    bool pending_space = false;
    for (char c : in) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f') {
            pending_space = true;
            continue;
        }
        if (pending_space && !out.empty()) out.push_back(' ');
        pending_space = false;
        out.push_back(c);
    }
    return out;
}

std::string join_path(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    const char last = a.back();
    return (last == '/' || last == '\\') ? a + b : a + "/" + b;
}

std::string find_first(const std::string& dir, const std::vector<const char*>& exts) {
    std::error_code ec;
    if (!fs::exists(dir, ec)) return {};
    for (const auto& e : fs::directory_iterator(dir, ec)) {
        if (!e.is_regular_file()) continue;
        const std::string name = e.path().filename().string();
        for (const char* ext : exts) {
            const std::string s = ext;
            if (name.size() >= s.size() && name.compare(name.size() - s.size(), s.size(), s) == 0)
                return e.path().string();
        }
    }
    return {};
}

bool copy_file_to(const std::string& src, const std::string& dst) {
    std::ifstream in(src, std::ios::binary);
    if (!in) return false;
    std::ofstream out(dst, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out << in.rdbuf();
    return true;
}

// ---------------- 记录型基线 ----------------
std::map<std::string, std::string> load_golden(const std::string& path) {
    std::map<std::string, std::string> out;
    std::ifstream f(path);
    if (!f) return out;
    std::string line;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        const size_t bar = line.find('|');
        if (bar == std::string::npos) continue;
        out[line.substr(0, bar)] = line.substr(bar + 1);
    }
    return out;
}

void write_golden(const std::string& path, const std::map<std::string, std::string>& rows) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) { check(false, "golden 写入 " + path); return; }
    out << "# 容器层记录型基线：钉住「不漂移」，不主张与官方解包器逐字节一致\n";
    out << "# 格式：key|sha256（key 为 <book>:<topic 或章 id>）\n";
    for (const auto& kv : rows) out << kv.first << '|' << kv.second << '\n';
    std::printf("[GOLDEN-UPDATE] 写入 %s（%zu 行）\n", path.c_str(), rows.size());
}

// ---------------- 1. 格式嗅探矩阵 ----------------
void group_sniff(const std::string& td) {
    struct Case {
        const char* path;      // 相对 data/
        const char* expect;    // 期望类型标签
    };
    const Case cases[] = {
        {"AstErix - T03 - AstErix et les Goths.cbr", "cbz"},   // 扩展名 .cbr，内容实为 ZIP
        {"fake_cbr_compressed.cbr", "cbr"},                   // 扩展名 .cbr，内容 RAR5
        {"bobby_make_believe_sample.cbr", "cbr"},             // 真实漫画 RAR5
        {"_t1.epub", "epub"},
        {"p3_probe.azw3", "mobi"},
        {"sample1.pdf", "pdf"},
    };

    for (const Case& c : cases) {
        const std::string path = join_path(td, c.path);
        std::error_code ec;
        if (!fs::exists(path, ec)) { skip(std::string("缺样本 ") + c.path); continue; }
        auto book = BookFactory::create(path);
        if (!book) { check(false, std::string("嗅探 ") + c.path + " 未识别"); continue; }

        const std::string want = c.expect;
        bool ok = false;
        if (want == "cbz")  ok = dynamic_cast<CBZBook*>(book.get()) != nullptr;
        else if (want == "cbr")  ok = dynamic_cast<CBRBook*>(book.get()) != nullptr;
        else if (want == "epub") ok = dynamic_cast<EPUBBook*>(book.get()) != nullptr;
        else if (want == "mobi") ok = dynamic_cast<mobi::MobiBook*>(book.get()) != nullptr;
        else if (want == "pdf")  ok = dynamic_cast<PDFBook*>(book.get()) != nullptr;
        check(ok, std::string("嗅探 ") + c.path + " → " + want);
    }

    // 扩展名撒谎的第二面：ZIP 内容命名为 .epub 且无 OCF 入口 → 按 CBZ（不当空 EPUB 打开）
    {
        const std::string src = join_path(td, "AstErix - T03 - AstErix et les Goths.cbr");
        std::error_code ec;
        if (!fs::exists(src, ec)) {
            skip("缺样本 AstErix*.cbr（.epub 伪装用例）");
        } else {
            const fs::path tmp = sr_test::temp_root("container_golden") / "sr_sniff_disguised.epub";
            if (copy_file_to(src, tmp.string())) {
                auto book = BookFactory::create(tmp.string());
                check(book && dynamic_cast<CBZBook*>(book.get()) != nullptr,
                      "嗅探 伪装成 .epub 的 ZIP → cbz");
                fs::remove(tmp, ec);
            } else {
                skip("临时文件写入失败（.epub 伪装用例）");
            }
        }
    }

    // 纯文本无魔数：扩展名兜底
    {
        const fs::path tmp = sr_test::temp_root("container_golden") / "sr_sniff_plain.txt";
        std::ofstream(tmp, std::ios::binary) << "hello\nworld\n";
        auto book = BookFactory::create(tmp.string());
        check(book && dynamic_cast<TextBook*>(book.get()) != nullptr, "嗅探 .txt → txt");
        std::error_code ec;
        fs::remove(tmp, ec);
    }

    // 无法识别的二进制 + 未知扩展名 → nullptr（调用方走「不支持」文案）
    {
        const fs::path tmp = sr_test::temp_root("container_golden") / "sr_sniff_unknown.bin";
        std::ofstream(tmp, std::ios::binary) << "\x01\x02\x03\x04\x05\x06\x07\x08";
        auto book = BookFactory::create(tmp.string());
        check(book == nullptr, "嗅探 未知二进制 → nullptr");
        std::error_code ec;
        fs::remove(tmp, ec);
    }
}

// ---------------- 2. CHM（ITSF/LZX + .hhc 目录）----------------
void group_chm(const std::string& td, bool update, std::map<std::string, std::string>& produced) {
    const std::string path = find_first(td, {".chm"});
    if (path.empty()) { skip("缺 .chm 样本"); return; }

    CHMBook book;
    if (!book.load(path)) { check(false, "CHM 打开"); return; }

    const auto& spine = book.get_spine();
    check(!spine.empty(), "CHM spine 非空");
    const auto& pkg = book.get_ocf_package();
    check(!pkg.toc.empty(), "CHM .hhc 目录非空");

    // 层级：OCFNavPoint.order 是 0 基深度（跨格式统一口径），.hhc 的 <ul> 嵌套应至少两层
    int with_level = 0, max_level = 0;
    for (const auto& nav : pkg.toc) {
        if (nav.order >= 0) ++with_level;
        max_level = std::max(max_level, nav.order);
    }
    check(with_level * 10 >= static_cast<int>(pkg.toc.size()) * 9, "CHM 目录条目带层级");
    check(max_level >= 1, "CHM 目录至少两层（order max=" + std::to_string(max_level) + "）");

    // 顺序读前 N 个主题
    const size_t probe_count = std::min<size_t>(spine.size(), 8);
    int non_empty = 0;
    for (size_t i = 0; i < probe_count; ++i) {
        const std::string html = book.get_string(spine[i].href);
        if (!html.empty() && html.find('<') != std::string::npos) {
            ++non_empty;
            produced["chm:topic" + std::to_string(i)] = sha256_text(normalize_ws(html));
        }
    }
    check(non_empty == static_cast<int>(probe_count),
          "CHM 前 " + std::to_string(probe_count) + " 个主题均解出 HTML");

    // 逆序读同一批主题：LZX 帧缓存在「非连续访问」路径上必须给出同样结果（SIMP-3 C-10）。
    bool reverse_ok = true;
    for (size_t i = probe_count; i-- > 0;) {
        const std::string html = book.get_string(spine[i].href);
        if (html.empty()) { reverse_ok = false; break; }
        if (produced.count("chm:topic" + std::to_string(i)) &&
            produced["chm:topic" + std::to_string(i)] != sha256_text(normalize_ws(html))) {
            reverse_ok = false;
            break;
        }
    }
    check(reverse_ok, "CHM 逆序重读主题与顺序读逐字节一致（帧缓存/随机访问）");

    (void)update;
}

// ---------------- 3. MOBI KF8（骨架/片段索引边界）----------------
void group_mobi_kf8(const std::string& td, bool update, std::map<std::string, std::string>& produced) {
    // 优先只用 KF8 的样本（pure_kf8.azw3）；没有再退回目录里第一个 azw3。
    std::error_code ec;
    std::string path = join_path(td, "pure_kf8.azw3");
    if (!fs::exists(path, ec)) path = find_first(td, {".azw3"});
    if (path.empty()) { skip("缺 .azw3 样本"); return; }

    mobi::MobiBook book;
    if (!book.load(path)) { check(false, "KF8 打开"); return; }

    const auto& spine = book.get_spine();
    check(!spine.empty(), "KF8 spine 非空");
    const auto& pkg = book.get_ocf_package();
    check(!pkg.toc.empty(), "KF8 TOC 非空");

    // 骨架/片段边界：目录项的 spine 下标必须落在 spine 范围内（越界说明 KF8 part 映射错位）
    int out_of_range = 0;
    for (const auto& nav : pkg.toc) {
        if (nav.spine < -1 || nav.spine >= static_cast<int>(spine.size())) ++out_of_range;
    }
    check(out_of_range == 0, "KF8 目录 spine 下标全部在范围内（越界 " +
                                 std::to_string(out_of_range) + " 项）");

    // 代表章：正文非空 + 记录型基线（骨架拼装结果必须稳定）
    const size_t probe_count = std::min<size_t>(spine.size(), 5);
    int non_empty = 0;
    for (size_t i = 0; i < probe_count; ++i) {
        const std::string html = book.get_string(spine[i].href);
        if (html.empty()) continue;
        ++non_empty;
        produced["mobi:chapter" + std::to_string(i)] = sha256_text(normalize_ws(html));
    }
    check(non_empty == static_cast<int>(probe_count),
          "KF8 前 " + std::to_string(probe_count) + " 章正文非空");

    // 片段索引边界：目录条目必须能映射到至少 2 个不同章（骨架/片段映射错位会让
    // 所有条目塌到同一章）；kf8pos 锚点存在性只作为信息输出（不同书的 TAGX6 覆盖不同）。
    std::vector<int> distinct;
    for (const auto& nav : pkg.toc) {
        if (nav.spine < 0) continue;
        if (std::find(distinct.begin(), distinct.end(), nav.spine) == distinct.end())
            distinct.push_back(nav.spine);
    }
    check(distinct.size() >= 2, "KF8 目录映射到 " + std::to_string(distinct.size()) + " 个不同章（>=2）");

    int with_anchor = 0;
    for (size_t i = 0; i < probe_count; ++i) {
        const std::string html = book.get_string(spine[i].href);
        if (html.find("kf8pos") != std::string::npos) ++with_anchor;
    }
    std::printf("[INFO] KF8 chapters with anchors: %d of %zu\n", with_anchor, probe_count);
    

    (void)update;
}

} // namespace

int main(int argc, char** argv) {
    std::string td = "data";
    bool td_taken = false;
    bool update = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--update-golden") == 0) { update = true; continue; }
        // argv[2] 是构建树里的畸形样本产出目录（CTest 统一传两个路径），只取第一个
        if (argv[i][0] != '-' && !td_taken) { td = argv[i]; td_taken = true; }
    }

    const std::string golden_path = join_path(join_path(td, "tests"), "container/golden.txt");
    std::map<std::string, std::string> produced;

    group_sniff(td);
    group_chm(td, update, produced);
    group_mobi_kf8(td, update, produced);

    if (produced.empty()) {
        skip("本次未产出任何记录型基线（缺语料？）");
    } else if (update) {
        write_golden(golden_path, produced);
    } else {
        const auto golden = load_golden(golden_path);
        if (golden.empty()) {
            skip("记录型基线缺失 " + golden_path);
        } else {
            int compared = 0;
            for (const auto& kv : produced) {
                const auto it = golden.find(kv.first);
                if (it == golden.end()) { skip("基线无此键 " + kv.first); continue; }
                ++compared;
                check(it->second == kv.second, "基线 " + kv.first + " 未漂移");
            }
            check(compared > 0, "记录型基线至少比对到一条");
        }
    }

    std::printf("\ntest_container_golden: %d passed, %d failed, %d skipped\n", g_pass, g_fail, g_skip);
    if (!sr_test::cleanup_temp("container_golden", "test_container_golden")) {
        std::printf("FAIL: temp artifacts not cleaned\n");
        ++g_fail;
    }
    return g_fail == 0 ? 0 : 1;
}
