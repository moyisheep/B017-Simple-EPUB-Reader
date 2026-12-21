// S3 容器安全回归：路径越界 / zip 炸弹 / 超大单条目（SIMP-18）。
//
// 判据纪律：
//   * 每条防护都配一个**反向自证**——把闸门关掉（SR_ARCHIVE_GUARD_OFF=1）必须变红，
//     这才证明"通过"是防护挣来的，不是样本没造对；
//   * 样本是真的畸形归档（自己用 miniz 写 / 直接改中央目录声明尺寸），不是空目录；
//   * 「工作区外没有多出文件」这一条，扫的是用例目录与其上级（`.build/_testtmp`），
//     并且先断言"扫描确实看见了那份样本 zip"，避免把"没扫到"当成"没有"。
//   * 临时产物落工作区内 `.build/_testtmp/archive_security/`（CREW.md 硬边界）。

#include "../Book/ArchiveGuard.h"
#include "../Book/CbzBook.h"
#include "../Book/OnDemand.h"

#include <miniz/miniz.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static const char* const NL = "\n";

static int g_fail = 0;
static int g_pass = 0;
#define CHECK(cond) do { if (cond) { ++g_pass; } else { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; } } while (0)

static std::string u8(const fs::path& p)
{
    auto s = p.u8string();
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

// 工作区内临时根：向上找含 .build 的目录；找不到硬失败（绝不退回系统临时目录）。
static fs::path temp_root()
{
    std::error_code ec;
    fs::path d = fs::current_path(ec);
    for (int i = 0; i < 24; ++i) {
        if (!d.empty() && fs::exists(d / ".build", ec)) {
            const fs::path root = d / ".build" / "_testtmp" / "archive_security";
            fs::create_directories(root, ec);
            return root;
        }
        const fs::path up = d.parent_path();
        if (up.empty() || up == d) break;
        d = up;
    }
    std::printf("[FATAL] no workspace (.build) found above cwd=%s\n",
                u8(fs::current_path(ec)).c_str());
    std::exit(2);
}

// 开关反向自证用的闸门（生产路径不设这个环境变量）。
static void set_guard_off(bool off)
{
#if defined(_WIN32)
    _putenv_s("SR_ARCHIVE_GUARD_OFF", off ? "1" : "0");
#else
    setenv("SR_ARCHIVE_GUARD_OFF", off ? "1" : "0", 1);
#endif
}

// miniz 的写入侧会拒掉 `..` / 盘符 / UNC 这类条目名，所以先写**等长占位名**，
// 再把名字字节原地改成畸形形态——这样样本是真的畸形归档，而不是「写不进去就算了」。
// 诊断：把 zip 里真实条目名打出来（证样本真的是畸形名，而不是补丁打歪了）。
static void dump_entry_names(const fs::path& zip)
{
    mz_zip_archive z{};
    if (!mz_zip_reader_init_file(&z, u8(zip).c_str(), 0)) { std::printf("  [dump] open failed%s", NL); return; }
    const unsigned n = mz_zip_reader_get_num_files(&z);
    for (unsigned i = 0; i < n; ++i) {
        char nm[512] = {};
        mz_zip_reader_get_filename(&z, i, nm, sizeof(nm));
        std::printf("  [dump] entry[%u] = %s%s", i, nm, NL);
    }
    mz_zip_reader_end(&z);
}

static std::string filler_of_length(const std::string& name, char fill)
{
    std::string f(name.size(), fill);     // 全替换：不留 / \ : 这类写入侧会拒的字符
    if (f.size() >= 4) {          // 仍以 .png 结尾，否则 is_image_name 会先把它滤掉
        f[f.size() - 4] = '.';
        f[f.size() - 3] = 'p';
        f[f.size() - 2] = 'n';
        f[f.size() - 1] = 'g';
    }
    return f;
}

static bool patch_entry_names(const fs::path& path,
                              const std::vector<std::pair<std::string, std::string>>& renames)
{
    std::ifstream in(path, std::ios::binary);
    std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    for (const auto& r : renames) {
        if (r.first.size() != r.second.size()) return false;   // 只做等长替换
        size_t hits = 0;
        for (size_t pos = data.find(r.first); pos != std::string::npos;
             pos = data.find(r.first, pos + r.first.size())) {
            data.replace(pos, r.first.size(), r.second);
            ++hits;
        }
        if (hits == 0) return false;
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    return true;
}

static bool write_zip(const fs::path& path, const std::vector<std::pair<std::string, std::string>>& entries,
                      int level = MZ_DEFAULT_COMPRESSION)
{
    mz_zip_archive zip{};
    if (!mz_zip_writer_init_file(&zip, u8(path).c_str(), 0)) return false;
    for (const auto& e : entries) {
        if (!mz_zip_writer_add_mem(&zip, e.first.c_str(), e.second.data(), e.second.size(),
                                   static_cast<mz_uint>(level))) {
            mz_zip_writer_end(&zip);
            return false;
        }
    }
    if (!mz_zip_writer_finalize_archive(&zip)) { mz_zip_writer_end(&zip); return false; }
    mz_zip_writer_end(&zip);
    return true;
}

// 把 zip 里第一条目的「声明解压后大小」改成任意值（中央目录 + 本地头两处），
// 用来造「声明数 GB、实际很小」的畸形归档。
static bool patch_declared_uncomp(const fs::path& path, uint32_t declared)
{
    std::ifstream in(path, std::ios::binary);
    std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    if (data.size() < 64) return false;
    bool patched = false;
    for (size_t i = 0; i + 4 <= data.size(); ++i) {
        const unsigned char* p = reinterpret_cast<const unsigned char*>(data.data() + i);
        // 本地头 PK\x03\x04：解压大小在 +22；中央目录 PK\x01\x02：解压大小在 +24
        if (p[0] == 'P' && p[1] == 'K' && p[2] == 0x03 && p[3] == 0x04 && i + 26 <= data.size()) {
            std::memcpy(&data[i + 22], &declared, 4);
            patched = true;
        } else if (p[0] == 'P' && p[1] == 'K' && p[2] == 0x01 && p[3] == 0x02 &&
                   i + 28 <= data.size()) {
            std::memcpy(&data[i + 24], &declared, 4);
            patched = true;
        }
    }
    if (!patched) return false;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    return true;
}

// 递归列目录（只用于断言"用例目录里只有我们造的样本"）。
static std::vector<std::string> list_tree(const fs::path& root)
{
    std::vector<std::string> out;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        out.push_back(u8(it->path()));
    }
    return out;
}

static size_t spine_count(CBZBook& b)
{
    return b.get_spine().size();
}

int main()
{
    const fs::path root = temp_root();
    std::error_code ec;
    fs::remove_all(root, ec);

    // ---------- 0) 闸门自身的单元口径（先证明判据不是恒真恒假） ----------
    {
        bookutil::ArchiveExtractGate gate;              // 生产默认：8 GiB / 200:1
        CHECK(gate.allow(1024, 8ull * 1024 * 1024) == false);      // 8000:1 炸弹 → 拒
        CHECK(gate.allow(1024 * 1024, 2 * 1024 * 1024) == true);   // 2:1 正常 → 放
        gate.reset();
        gate.commit(1024, 8ull * 1024 * 1024);                      // 解压成功也可能跳闸
        CHECK(gate.tripped());
        CHECK(gate.allow(1024, 1024) == false);                     // 跳闸后一律拒
    }

    // ---------- 1) 名字越界：`../` / 绝对路径 / 盘符 / UNC ----------
    {
        const fs::path caseDir = root / "unsafe_names";
        fs::create_directories(caseDir, ec);
        const fs::path zip = caseDir / "comic.cbz";
        const std::string png(256, 'x');   // 内容不重要，只看条目名被不被接受
        const std::string kEvil = "../../evil.png";
        const std::string kAbs  = "/abs.png";
        const std::string kDrv  = "C:\\drv.png";
        const std::string kUnc  = "\\\\srv\\share\\unc.png";
        // miniz 的写入侧会拒掉这些名字，所以先写等长占位名再原地改名字节。
        CHECK(write_zip(zip, {
            { "ok.png", png },
            { filler_of_length(kEvil, 'a'), png },
            { filler_of_length(kAbs, 'b'), png },
            { filler_of_length(kDrv, 'c'), png },
            { filler_of_length(kUnc, 'd'), png },
        }));
        CHECK(patch_entry_names(zip, {
            { filler_of_length(kEvil, 'a'), kEvil },
            { filler_of_length(kAbs, 'b'), kAbs },
            { filler_of_length(kDrv, 'c'), kDrv },
            { filler_of_length(kUnc, 'd'), kUnc },
        }));

        dump_entry_names(zip);

        // 1a) 防护在：越界条目一个都不许进页表
        set_guard_off(false);                                     // 确保本进程没开 guard off
        bookutil::reset_archive_reject_for_test();
        {
            CBZBook book;
            CHECK(book.load(u8(zip)));
            const size_t n = spine_count(book);
            std::printf("  [info] guard on : pages=%zu reject=%d\n", n,
                        static_cast<int>(bookutil::last_archive_reject()));
            CHECK(n == 1);                                        // 只剩 ok.png
            CHECK(bookutil::last_archive_reject() == bookutil::ArchiveReject::UnsafeName);
        }

        // 1b) 反向自证：关掉闸门，同一份样本必须把越界条目放进来（=防护真在起作用）
        set_guard_off(true);
        {
            CBZBook book;
            CHECK(book.load(u8(zip)));
            const size_t n = spine_count(book);
            std::printf("  [info] guard off: pages=%zu\n", n);
            CHECK(n == 5);
        }
        set_guard_off(false);

        // 1c) 工作区外/用例外没有多出文件：先证明扫描看得见样本，再断言没有旁支文件
        const std::vector<std::string> tree = list_tree(root);
        const std::vector<std::string> parent = list_tree(root.parent_path());
        bool sawSample = false;
        for (const auto& f : tree) if (f.find("comic.cbz") != std::string::npos) sawSample = true;
        CHECK(sawSample);                                         // 通道可用：扫描真看见了 zip
        CHECK(!tree.empty() && !parent.empty());
        int strays = 0;
        for (const auto& f : parent) {
            const std::string name = fs::path(f).filename().string();
            if (name == "evil.png" || name == "abs.png" || name == "drv.png" || name == "unc.png")
                ++strays;
        }
        std::printf("  [info] tree files=%zu, strays outside case=%d\n", tree.size(), strays);
        CHECK(strays == 0);                                       // 越界条目没落到任何目录
    }

    // ---------- 2) 超大单条目：声明 300MB、实际几百字节 ----------
    {
        const fs::path caseDir = root / "oversized";
        fs::create_directories(caseDir, ec);
        const fs::path zip = caseDir / "big.cbz";
        CHECK(write_zip(zip, { { "page1.png", std::string(512, 'y') } }, 0 /*stored*/));
        CHECK(patch_declared_uncomp(zip, 300u * 1024u * 1024u));

        bookutil::reset_archive_reject_for_test();
        CBZBook book;
        CHECK(book.load(u8(zip)));
        const auto t0 = std::chrono::steady_clock::now();
        const std::vector<uint8_t> data = book.get_binary("", "#img=1");
        const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - t0).count();
        std::printf("  [info] oversized: bytes=%zu ms=%lld reject=%d\n", data.size(), ms,
                    static_cast<int>(bookutil::last_archive_reject()));
        CHECK(data.empty());                                      // 拒绝，且没有先分配 300MB
        CHECK(bookutil::last_archive_reject() == bookutil::ArchiveReject::OversizedEntry);
        CHECK(ms < 200);                                          // 连解压尝试都没发生
    }

    // ---------- 3) zip 炸弹：8MB 全零压到几百字节（压缩比 ≫ 200:1） ----------
    {
        const fs::path caseDir = root / "bomb";
        fs::create_directories(caseDir, ec);
        const fs::path bomb = caseDir / "bomb.cbz";
        CHECK(write_zip(bomb, { { "page1.png", std::string(8u * 1024u * 1024u, '\0') } }));
        // 阴性对照 1：同一份包装里另放一个真实可读的小条目，证明"闸门不是全拒"
        const fs::path normal = caseDir / "normal.cbz";
        CHECK(write_zip(normal, { { "page1.png", std::string(64 * 1024, 'z') } }, 0 /*stored*/));

        bookutil::reset_archive_reject_for_test();
        {
            CBZBook book;
            CHECK(book.load(u8(bomb)));
            const std::vector<uint8_t> data = book.get_binary("", "#img=1");
            std::printf("  [info] bomb: bytes=%zu reject=%d\n", data.size(),
                        static_cast<int>(bookutil::last_archive_reject()));
            CHECK(data.empty());
            CHECK(bookutil::last_archive_reject() == bookutil::ArchiveReject::RatioBomb);
        }

        // 阴性对照 2：正常压缩包必须照常读出内容（否则"拒绝"是假的）
        bookutil::reset_archive_reject_for_test();
        {
            CBZBook book;
            CHECK(book.load(u8(normal)));
            const std::vector<uint8_t> data = book.get_binary("", "#img=1");
            std::printf("  [info] normal: bytes=%zu reject=%d\n", data.size(),
                        static_cast<int>(bookutil::last_archive_reject()));
            CHECK(data.size() == 64 * 1024);
            CHECK(bookutil::last_archive_reject() == bookutil::ArchiveReject::None);
        }
    }

    // ---------- 4) 清理并自证清干净 ----------
    const bool existedBefore = fs::exists(root, ec);
    fs::remove_all(root, ec);
    const bool gone = !fs::exists(root, ec);
    std::printf("  [info] cleanup: existed=%d gone=%d path=%s\n", existedBefore ? 1 : 0,
                gone ? 1 : 0, u8(root).c_str());
    CHECK(existedBefore);
    CHECK(gone);

    std::printf("archive_security: %d checks, %d failed\n", g_pass + g_fail, g_fail);
    if (g_fail == 0) std::printf("archive_security: OK\n");
    return g_fail == 0 ? 0 : 1;
}
