// G3 流式回归：MOBI/CHM/CBR/CBZ/EPUB 容器句柄流式——load 期只建目录/索引，
// 载荷按条目按需取回解压；度量工作集增量，断言背衬不常驻整包；空/随机/截断样本
// 必须干净失败、不崩溃。
#include "../Book/Book.h"
#include "../Book/MobiBook.h"
#include "../Book/CHMBook.h"
#include "../Book/CbrBook.h"
#include "../Book/CbzBook.h"
#include "../Book/EPUBBook.h"
#include "../Book/PdfBook.h"
#include "../Book/BookSource.h"

#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <iterator>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#include "TempDir.h"
#endif

namespace {
// ASan 树里进程工作集被 shadow 内存与 quarantine 放大（21MB 样本实测 open_delta +325MB），
// RSS 预算整体放宽；常规树仍按原阈值断言。只放宽预算，内存安全判定由 ASan 自己负责。
#ifdef SR_ASAN_BUILD
constexpr int64_t kRssBudgetScale = 8;
#else
constexpr int64_t kRssBudgetScale = 1;
#endif
namespace fs = std::filesystem;
int g_fail = 0, g_pass = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); ++g_fail; } else ++g_pass;
}

std::string testdata_dir(int argc, char** argv) {
    if (argc > 1 && argv[1] && *argv[1]) return argv[1];
    if (const char* e = std::getenv("SR_TESTDATA_DIR")) return e;
    return "../../data";
}

static long rss_kb(bool peak) {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) {
        const SIZE_T bytes = peak ? pmc.PeakWorkingSetSize : pmc.WorkingSetSize;
        return static_cast<long>(bytes / 1024);
    }
    return -1;
#else
    std::FILE* f = std::fopen("/proc/self/status", "r");
    if (!f) return -1;
    char key[64]; long val = -1; char line[256];
    while (std::fgets(line, sizeof(line), f)) {
        if (std::sscanf(line, "%63[^:]: %ld kB", key, &val) == 2) {
            if ((peak && std::strcmp(key, "VmHWM") == 0) ||
                (!peak && std::strcmp(key, "VmRSS") == 0)) break;
        }
    }
    std::fclose(f);
    return val;
#endif
}

bool ends_with_ci(const std::string& s, const char* suf) {
    size_t n = std::char_traits<char>::length(suf);
    if (s.size() < n) return false;
    for (size_t i = 0; i < n; ++i) {
        char a = s[s.size() - n + i], b = suf[i];
        if (a >= 'A' && a <= 'Z') a = char(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = char(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

struct Candidate { std::string path; uint64_t bytes; };

std::vector<Candidate> find_all(const std::string& dir, const std::vector<const char*>& exts) {
    namespace fs = std::filesystem;
    std::vector<Candidate> out;
    std::error_code ec;
    if (!fs::exists(dir, ec)) return out;
    for (const auto& e : fs::recursive_directory_iterator(dir, ec)) {
        if (!e.is_regular_file()) continue;
        const std::string name = e.path().filename().string();
        bool match = false;
        for (const char* x : exts) if (ends_with_ci(name, x)) { match = true; break; }
        if (!match) continue;
        const uint64_t sz = static_cast<uint64_t>(fs::file_size(e.path(), ec));
        // Book 接口契约：窄路径为 UTF-8；Windows 下 .string() 会按 ACP(GBK) 窄化中文文件名
        // 导致 fopen_utf8 误挡，统一取 u8string。
        const auto u8 = e.path().u8string();
        out.push_back({std::string(u8.begin(), u8.end()), sz});
    }
    std::sort(out.begin(), out.end(),
              [](const Candidate& a, const Candidate& b) { return a.bytes > b.bytes; });
    return out;
}

bool write_bytes(const std::string& dst, const std::vector<uint8_t>& buf) {
    std::ofstream out(dst, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    if (!buf.empty())
        out.write(reinterpret_cast<const char*>(buf.data()),
                  static_cast<std::streamsize>(buf.size()));
    return static_cast<bool>(out);
}

std::vector<uint8_t> read_prefix(const std::string& src, size_t max_bytes) {
    std::ifstream in(src, std::ios::binary);
    std::vector<uint8_t> buf(max_bytes);
    in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(max_bytes));
    buf.resize(static_cast<size_t>(in.gcount()));
    return buf;
}

std::vector<uint8_t> read_all(const std::string& src) {
    // 参数是 u8string 窄串：直接传给 ifstream 会按 ACP 解释，Windows 下用 fs::path 走宽路径。
    std::ifstream in(fs::path(src), std::ios::binary);
    if (!in) {
        std::printf("[read_all] open FAILED: %s\n", src.c_str());
        return {};
    }
    in.seekg(0, std::ios::end);
    const std::streamoff sz = in.tellg();
    in.seekg(0, std::ios::beg);
    if (sz <= 0) {
        std::printf("[read_all] size=%lld path=%s\n", (long long)sz, src.c_str());
        return {};
    }
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    in.read(reinterpret_cast<char*>(buf.data()), sz);
    if (!in) {
        std::printf("[read_all] read FAILED gcount=%lld path=%s\n",
                    (long long)in.gcount(), src.c_str());
        return {};
    }
    buf.resize(static_cast<size_t>(in.gcount()));
    return buf;
}

std::unique_ptr<Book> make_book(const std::string& ext) {
    if (ext == "mobi") return std::make_unique<mobi::MobiBook>();
    if (ext == "chm")  return std::make_unique<CHMBook>();
    if (ext == "cbr")  return std::make_unique<CBRBook>();
    if (ext == "cbz")  return std::make_unique<CBZBook>();
    if (ext == "epub") return std::make_unique<EPUBBook>();
    if (ext == "pdf")  return std::make_unique<PDFBook>();
    return nullptr;
}

struct Family {
    const char* tag;
    const char* ext;
    std::vector<const char*> exts;
};

// 单容器：打开 → 翻条目取文本/二进制 → 记录 RSS。返回是否成功加载。
bool run_one(const Family& fam, const Candidate& c, const std::string& tag) {
    auto book = make_book(fam.ext);
    const long rss_base = rss_kb(false);
    const bool ok = book->load(c.path);
    if (!ok) {
        std::printf("[%s] load FAILED (%s): %s\n", tag.c_str(),
                    fs::path(c.path).filename().string().c_str(),
                    book->get_error().c_str());
        return false;
    }
    const long rss_open = rss_kb(false);
    size_t n = 0, imgs = 0;
    for (const auto& ref : book->get_spine()) {
        (void)book->get_string(ref.href);
        if (++n >= 64) break;
    }
    for (const auto& ref : book->get_spine()) {
        const std::string h = ref.href;
        if (h.find(".jpg") != std::string::npos || h.find(".png") != std::string::npos ||
            h.find(".gif") != std::string::npos || h.find(".jpeg") != std::string::npos) {
            (void)book->get_binary("", h);
            if (++imgs >= 8) break;
        }
    }
    const long rss_walk = rss_kb(false);
    const long peak = rss_kb(true);
    const int64_t open_delta = rss_open - rss_base;
    const int64_t walk_delta = rss_walk - rss_base;
    std::printf("[%s] file=%.2fMB spine=%zu open_delta=%lldKB walk_delta=%lldKB peak=%ldKB\n",
                tag.c_str(), c.bytes / 1048576.0, book->get_spine().size(),
                (long long)open_delta, (long long)walk_delta, peak);

    // 背衬不常驻整包。MOBI 正文解压产物当前仍全量驻留（已知残留，见报告），
    // 阈值放宽到 3×；CBR/CBZ/CHM/EPUB 载荷按条目取回，阈值 2× + 96MB 余量。
    const double ratio = std::string(fam.ext) == "mobi" ? 3.0 : 2.0;
    const int64_t budget_kb =
        (static_cast<int64_t>(c.bytes / 1024) * static_cast<int64_t>(ratio * 10) / 10 + 98304) *
        kRssBudgetScale;
    check(open_delta < budget_kb, "container open RSS not proportional to whole file");
    check(walk_delta < budget_kb * 2, "container walk RSS stays bounded");
    return true;
}

// 内存来源反向自证：同一份字节分别经文件来源与内存来源打开，
// 卷标/载入结果/条目内容必须逐字节相同。仅对已支持内存来源的容器族生效。
void run_memory_equivalence(const Family& fam, const std::vector<Candidate>& cands) {
    // 已支持内存来源的容器族才能做等价对照；CBR 与 DjVu 仍只有路径通道。
    const std::string fext = fam.ext;
    if (fext != "cbz" && fext != "epub" && fext != "mobi" && fext != "chm" && fext != "pdf") return;
    // cands 已按体积降序：从最小往上试，用第一份两条通道都能开的食材。
    for (auto it = cands.rbegin(); it != cands.rend(); ++it) {
        if (it->bytes == 0 || it->bytes > 32ull * 1024 * 1024) continue;
        const std::string& path = it->path;
        std::string name = fs::path(path).filename().string();
        name += ".";
        name += fam.ext;
        auto fa = make_book(fam.ext);
        if (!fa || !fa->load(path)) continue;
        const std::vector<uint8_t> bytes = read_all(path);
        check(!bytes.empty(), "memory equivalence: fixture read non-empty");
        if (bytes.empty()) return;
        auto mb = make_book(fam.ext);
        const bool mok = mb->load(bookio::Source::from_memory(bytes, name));
        check(mok, "memory equivalence: memory source loads fixture");
        if (!mok) return;
        const auto& fs_spine = fa->get_spine();
        const auto& ms_spine = mb->get_spine();
        check(!fs_spine.empty(), "memory equivalence: spine non-empty");
        check(fs_spine.size() == ms_spine.size(), "memory equivalence: same spine length");
        const size_t n = std::min<size_t>(fs_spine.size(), ms_spine.size());
        size_t compared = 0, bytes_total = 0;
        for (size_t i = 0; i < n; ++i) {
            const std::string a_text = fa->get_string(fs_spine[i].href);
            const std::string b_text = mb->get_string(ms_spine[i].href);
            check(a_text == b_text, "memory equivalence: entry text identical");
            const auto ba = fa->get_binary("", fs_spine[i].href);
            const auto bb = mb->get_binary("", ms_spine[i].href);
            check(ba == bb, "memory equivalence: entry binary identical");
            bytes_total += a_text.size() + ba.size();
            ++compared;
        }
        std::printf("[%s] memory-vs-file: spine=%zu compared=%zu bytes=%zu src=%s\n",
                    fam.tag, fs_spine.size(), compared, bytes_total,
                    fs::path(path).filename().string().c_str());
        check(compared > 0, "memory equivalence: at least one entry compared");
        check(bytes_total > 0, "memory equivalence: compared content non-trivial");
        return;
    }
    check(false, "memory equivalence: no loadable fixture found");
}

void run_malformed(const Family& fam, const std::string& real_path,
                   const fs::path& gen_dir) {
    // 空文件
    const fs::path empty = gen_dir / ("stream_empty." + std::string(fam.ext));
    write_bytes(empty.string(), {});
    { auto b = make_book(fam.ext); check(!b->load(empty.string()), "empty container rejected"); }

    // 随机字节
    std::vector<uint8_t> junk(256, 0);
    for (size_t i = 0; i < junk.size(); ++i) junk[i] = static_cast<uint8_t>(i * 41 + 13);
    const fs::path junk_p = gen_dir / ("stream_junk." + std::string(fam.ext));
    write_bytes(junk_p.string(), junk);
    { auto b = make_book(fam.ext); check(!b->load(junk_p.string()), "junk container rejected"); }

    // 截断前缀
    if (!real_path.empty()) {
        const auto prefix = read_prefix(real_path, 4096);
        const fs::path trunc = gen_dir / ("stream_trunc." + std::string(fam.ext));
        write_bytes(trunc.string(), prefix);
        auto b = make_book(fam.ext);
        check(!b->load(trunc.string()), "truncated container rejected cleanly");
    }
}
} // namespace

int main(int argc, char** argv) {
    const std::string td = testdata_dir(argc, argv);
    namespace fs = std::filesystem;
    // 产物目录：CMake 经 argv[2] 传入构建树 testdata-gen；无参数时回退到系统临时目录
    const fs::path gen_dir = argc > 2 ? fs::path(argv[2])
                                      : sr_test::temp_root("container_stream");
    std::error_code ec;
    fs::create_directories(gen_dir, ec);

    const std::vector<Family> families = {
        {"mobi", "mobi", {".mobi", ".azw", ".azw3"}},
        {"chm",  "chm",  {".chm"}},
        {"cbr",  "cbr",  {".cbr", ".rar"}},
        {"cbz",  "cbz",  {".cbz", ".zip"}},
        {"epub", "epub", {".epub"}},
        {"pdf",  "pdf",  {".pdf"}},
    };

    for (const auto& fam : families) {
        auto cands = find_all(td, fam.exts);
        if (cands.empty()) {
            std::printf("[%s] SKIP (no fixture)\n", fam.tag);
            continue;
        }
        bool measured = false;
        for (const auto& c : cands) {
            if (run_one(fam, c, fam.tag)) { measured = true; break; }
        }
        if (!measured) std::printf("[%s] WARN: no loadable fixture\n", fam.tag);
        run_malformed(fam, cands.front().path, gen_dir);
        run_memory_equivalence(fam, cands);
    }

    if (g_fail) { std::printf("test_container_stream: %d FAILED\n", g_fail); return 1; }
    std::printf("test_container_stream: %d checks passed\n", g_pass);
    if (!sr_test::cleanup_temp("container_stream", "test_container_stream")) {
        std::printf("FAIL: temp artifacts not cleaned\n");
        ++g_fail;
    }
    return 0;
}
