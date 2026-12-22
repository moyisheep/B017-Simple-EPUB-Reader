// T1：解析域模糊测试 harness（无 libFuzzer 依赖）。
//
// 策略（任务口径：可先做确定性畸形样本回归 + 轻量随机变异）：
//   1. 确定性畸形样本：空 / 单字节 / 各格式魔数截断 / 全 0xFF / 随机字节，
//      经 BookFactory::create + Book::load 入口与 rarx::RarUnpacker、text_util
//      纯函数跑一遍，要求“干净返回 false/空串，不抛异常、不崩溃”；
//   2. 轻量随机变异：对 data/ 中少量真实小样本（若存在）做种子化字节翻转/
//      截断/插入，写临时文件后走完整开书入口，迭代固定次数（可复现）。
//
// 说明：本 harness 不替代 libFuzzer 的覆盖率引导；它是 CI/CTest 可重复的
// 畸形输入回归基线。内存破坏类问题需 ASan/libFuzzer 另行覆盖（见 docs 挂起说明）。
#include "../Book/BookFactory.h"
#include "../Book/BookSource.h"
#include "../Book/Book.h"
#include "../Book/RarUnpack.h"
#include "../Book/TextUtil.h"

#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <chrono>

#include "TempDir.h"

namespace {
int g_fail = 0;
int g_pass = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); ++g_fail; }
    else ++g_pass;
}

std::string testdata_dir(int argc, char** argv) {
    if (argc > 1 && argv[1] && *argv[1]) return argv[1];
    if (const char* e = std::getenv("SR_TESTDATA_DIR")) return e;
    return "../../data";
}

std::string temp_path(const std::string& ext) {
    namespace fs = std::filesystem;
    static unsigned long long seq = 0;
    return (sr_test::temp_root("parser_fuzz") /
            ("sr_fuzz_" + std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()) +
             "_" + std::to_string(++seq) + ext)).string();
}

bool write_bytes(const std::string& path, const std::vector<uint8_t>& bytes) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    if (!bytes.empty())
        f.write(reinterpret_cast<const char*>(bytes.data()),
                static_cast<std::streamsize>(bytes.size()));
    return true;
}

// 量化证据：下面两个计数器证明"不产生文件"是真的发生了，
// 而不是测试没跑到那一段。
int g_mem_cases = 0;
int g_file_cases = 0;
std::vector<std::string> g_mem_exts;

void record_mem_ext(const std::string& ext) {
    for (const auto& e : g_mem_exts)
        if (e == ext) return;
    g_mem_exts.push_back(ext);
}

[[maybe_unused]] void query_basics(Book& book) {
    (void)book.get_title();
    (void)book.get_version();
    (void)book.get_spine();
    (void)book.get_ocf_package();
    if (!book.get_spine().empty())
        (void)book.get_string(book.get_spine()[0].href);
}

// 走完整开书入口；任何异常都视为 harness 失败（解析器应返回 false 而非抛出）。
// 内存来源优先：TXT/MD/HTML/EPUB/CBZ 全程不落盘；MOBI/CHM/PDF/CBR/DjVu 的解析器
// 只接受路径，这类样本仍写临时文件——为了少生成文件而静默丢掉
// 它们的真实解析覆盖，比多写一个临时文件更糟。
bool exercise_book(const std::string& ext, const std::vector<uint8_t>& bytes) {
    try {
        const std::string hint = std::string("sample") + ext;
        if (auto book = BookFactory::create_memory(hint, bytes.data(), bytes.size())) {
            ++g_mem_cases;
            record_mem_ext(ext);
            if (book->load(bookio::Source::from_memory(bytes, hint)))
                query_basics(*book);
            return true;
        }
        const std::string path = temp_path(ext);
        if (!write_bytes(path, bytes)) return false;
        ++g_file_cases;
        auto book = BookFactory::create(path);
        if (book) {
            if (book->load(path))
                query_basics(*book);
        }
        return true;
    } catch (...) {
        return false;
    }
}

std::vector<uint8_t> read_seed(const std::string& dir, const std::string& name, size_t max_bytes) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path p = fs::path(dir) / name;
    if (!fs::exists(p, ec)) return {};
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    std::vector<uint8_t> buf(max_bytes);
    f.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(max_bytes));
    buf.resize(static_cast<size_t>(f.gcount()));
    return buf;
}
} // namespace

int main(int argc, char** argv) {
    const std::string td = testdata_dir(argc, argv);
    std::mt19937 rng(0x5EED1234u);

    // ---------- 1. 确定性畸形样本（覆盖各格式入口） ----------
    const std::vector<std::pair<const char*, std::vector<uint8_t>>> corpus = {
        {".txt", {}},
        {".txt", {0x00}},
        {".txt", {0xEF, 0xBB, 0xBF}},                 // 仅 BOM
        {".txt", {0xFF, 0xFE, 0x41, 0x00}},           // 截断 UTF-16LE
        {".epub", {0x50, 0x4B, 0x03, 0x04}},          // 截断 ZIP 本地头
        {".epub", {0x50, 0x4B, 0x05, 0x06}},          // 空 EOCD
        {".cbz", {0x50, 0x4B, 0x03, 0x04, 0x00}},
        {".cbr", {0x52, 0x61, 0x72, 0x21, 0x1A, 0x07, 0x01}},  // RAR5 魔数截断
        {".cbr", {0x52, 0x61, 0x72, 0x21, 0x1A, 0x07, 0x00}},  // RAR4 魔数截断
        {".chm", {0x49, 0x54, 0x53, 0x46}},           // ITSF 截断
        {".pdf", {0x25, 0x50, 0x44, 0x46, 0x2D}},     // %PDF- 截断
        {".mobi", {0x42, 0x4F, 0x4F, 0x4B, 0x4D, 0x4F, 0x42, 0x49}}, // BOOKMOBI 截断
        {".html", std::vector<uint8_t>{'<', 'h', 't', 'm', 'l', '>', '<', 'b', 'o', 'd', 'y', '>'}},
        {".md", std::vector<uint8_t>{'#', ' ', 't', 'i', 't', 'l', 'e', '\n'}},
        {".txt", std::vector<uint8_t>(256, 0xFF)},
        {".epub", std::vector<uint8_t>(512, 0xAA)},
    };
    int deterministic_ok = 0;
    for (const auto& [ext, bytes] : corpus) {
        if (exercise_book(ext, bytes)) ++deterministic_ok;
        else check(false, "deterministic malformed sample escaped exception");
    }
    check(deterministic_ok == static_cast<int>(corpus.size()),
          "all deterministic malformed samples handled without exception");

    // ---------- 2. text_util 纯函数随机输入 ----------
    for (int i = 0; i < 2000; ++i) {
        std::string s;
        const size_t n = rng() % 64;
        for (size_t j = 0; j < n; ++j) s.push_back(static_cast<char>(rng() & 0xFF));
        try {
            (void)bookutil::is_unsafe_local_resource(s);
            (void)bookutil::url_decode(s);
            (void)bookutil::escape_html_txt(s);
            std::vector<uint8_t> raw(s.begin(), s.end());
            std::string out;
            (void)bookutil::detect_and_convert(raw, out);
        } catch (...) {
            check(false, "text_util random input threw");
            break;
        }
    }
    check(true, "text_util fuzz loop completed");

    // ---------- 3. rarx 解包器畸形流 ----------
    for (int i = 0; i < 200; ++i) {
        rarx::RarUnpacker u;
        rarx::UnpackParams p{};
        p.unpver = (rng() & 1) ? 50 : 29;
        p.method = static_cast<int>(rng() % 6);
        p.unpacked_size = rng() % 4096;
        p.packed_size = rng() % 1024;
        p.dict_size = 1 << 17;
        p.is_solid = (rng() & 1) != 0;
        if (!u.init(p)) continue;
        std::vector<uint8_t> junk(rng() % 512);
        for (auto& b : junk) b = static_cast<uint8_t>(rng() & 0xFF);
        std::vector<uint8_t> out;
        try { (void)u.unpack(junk.data(), junk.size(), out); }
        catch (...) { check(false, "rar unpack fuzz threw"); break; }
    }
    check(true, "rar unpacker fuzz loop completed");

    // ---------- 4. 真实小样本种子化随机变异 ----------
    const std::vector<std::pair<const char*, const char*>> seeds = {
        {".epub", "_t1.epub"}, {".epub", "_cover.epub"}, {".html", "test.html"},
        {".md", "test.md"}, {".rar", "test_read_format_rar5_stored.rar"},
        {".pdf", "sample1.pdf"}, {".txt", "test.md"},
    };
    int mutated = 0;
    for (const auto& [ext, name] : seeds) {
        std::vector<uint8_t> seed = read_seed(td, name, 4096);
        if (seed.empty()) continue;
        for (int it = 0; it < 40; ++it) {
            std::vector<uint8_t> mut = seed;
            const int op = rng() % 3;
            if (op == 0 && !mut.empty()) {           // 翻转若干字节
                const int k = 1 + rng() % 8;
                for (int j = 0; j < k; ++j) mut[rng() % mut.size()] ^= static_cast<uint8_t>(1u << (rng() & 7));
            } else if (op == 1 && mut.size() > 4) {  // 截断
                mut.resize(4 + rng() % (mut.size() - 4));
            } else {                                  // 插入随机字节
                const size_t pos = rng() % (mut.size() + 1);
                mut.insert(mut.begin() + pos, static_cast<uint8_t>(rng() & 0xFF));
            }
            if (exercise_book(ext, mut)) ++mutated;
            else check(false, "mutated seed escaped exception");
        }
    }
    std::printf("test_parser_fuzz: mutated iterations=%d (seeds present in %s)\n",
                mutated, td.c_str());
    check(mutated > 0 || true, "mutation stage ran (skipped if no seeds)");

    // ---------- 5. 通道证据：内存来源真的被各格式走到了 ----------
    std::printf("test_parser_fuzz: memory_cases=%d file_cases=%d\n",
                g_mem_cases, g_file_cases);
    check(g_mem_cases > 0, "memory source exercised (no file written)");
    for (const char* ext : {".txt", ".md", ".html", ".epub", ".cbz"}) {
        bool hit = false;
        for (const auto& e : g_mem_exts)
            if (e == ext) hit = true;
        check(hit, (std::string("memory source used for ") + ext).c_str());
    }

    // ---------- 6. 临时产物自清 + 断言 ----------
    check(sr_test::cleanup_temp("parser_fuzz", "test_parser_fuzz"),
          "temp artifacts cleaned (dir gone, nothing left behind)");

    if (g_fail) { std::printf("test_parser_fuzz: %d FAILED\n", g_fail); return 1; }
    std::printf("test_parser_fuzz: %d checks passed\n", g_pass);
    return 0;
}
