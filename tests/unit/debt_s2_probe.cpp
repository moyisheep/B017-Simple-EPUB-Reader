// ============================================================
// debt_s2_probe.cpp —— DebtS2 批 Book 层安全/解析残留的语料复验驱动（非 CTest 目标）
//
// 用法：debt_s2_probe [testdata_dir] [out_dir]
// 逐本真实语料走 BookFactory::create → load → spine/get_string/get_binary，
// 记录 before/after 行为证据；解析失败按"优雅报错"记录，崩溃即非零退出。
// 覆盖条目：A3-1 并发锁（编译/接入）、A3-2 TXT 超长行、A3-3 MOBI KF8、
//           A3-4 CBR LRU/加密位、A3-6 解压边界、A3-8 PPMd 截断、A3-9 RAR5 滤波器。
// ============================================================
#include "../Platform/OutputDir.h"
#include "../Book/BookFactory.h"
#include "../Book/Book.h"
#include "../Book/RarUnpack.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static int g_fail = 0;

static void report_book(const char* label, const fs::path& book) {
    try {
    std::error_code ec;
    if (!fs::exists(book, ec)) {
        std::cout << "[SKIP] " << label << " (" << book.filename().string() << " 不存在)\n";
        return;
    }
    const auto u8 = book.generic_u8string();
    const std::string path(u8.begin(), u8.end());
    auto b = BookFactory::create(path);
    if (!b) { std::cout << "[SKIP] " << label << ": factory=null\n"; return; }

    if (!b->load(path)) {
        std::cout << "[GRACEFUL-FAIL] " << label << ": load err=\"" << b->get_error() << "\"\n";
        return;   // 加密/损坏语料：优雅失败即符合预期，不计失败
    }
    const auto& spine = b->get_spine();
    std::cout << "[LOADED] " << label << " title=\"" << b->get_title()
              << "\" spine=" << spine.size() << " paged=" << (b->is_paged() ? 1 : 0) << "\n";

    size_t worst = 0;
    for (size_t i = 0; i < spine.size() && i < 8; ++i) {
        const std::string html = b->get_string(spine[i].href);
        if (html.size() > worst) worst = html.size();
        std::cout << "  ch[" << i << "] href=\"" << spine[i].href
                  << "\" bytes=" << html.size() << "\n";
    }
    if (spine.empty() || worst == 0) {
        std::cout << "[FAIL] " << label << ": 章节内容为空\n";
        ++g_fail;
        return;
    }

    // 资源取流复验：图像页 / flow_1.css / image_1（命中则报字节数，未命中不视为失败）
    for (const char* key : {"#img=1", "flow_1.css", "image_1.jpg", "image_1.png"}) {
        auto bin = b->get_binary("", key);
        std::cout << "  binary \"" << key << "\" -> " << bin.size() << " bytes\n";
    }
    } catch (const std::exception& e) {
        std::cout << "[EXC] " << label << ": " << e.what() << "\n";
        ++g_fail;
    } catch (...) {
        std::cout << "[EXC] " << label << ": unknown\n";
        ++g_fail;
    }
}

// A3-2：构造无换行超长行（3MB）临时 TXT，加载后必须产出章节且不崩溃
static void probe_txt_long_line(const fs::path& out) {
    const fs::path p = out / "s2_longline.txt";
    {
        std::ofstream f(p, std::ios::binary);
        f << "第一章 长行测试\n";
        for (int i = 0; i < 3 * 1024 * 1024; ++i) f << "a";   // 单行 ~3MB（超 1MB 上限）
        f << "\n第二章 收尾\n";
    }
    const auto u8 = p.generic_u8string();
    const std::string path(u8.begin(), u8.end());
    auto b = BookFactory::create(path);
    if (!b || !b->load(path)) {
        std::cout << "[FAIL] TXT 超长行加载失败: " << (b ? b->get_error() : "null") << "\n";
        ++g_fail;
        return;
    }
    const auto& spine = b->get_spine();
    size_t total = 0;
    for (const auto& r : spine) total += b->get_string(r.href).size();
    std::cout << "[LOADED] TXT 超长行 spine=" << spine.size() << " html_bytes=" << total << "\n";
    if (spine.empty() || total < 3 * 1024 * 1024 / 2) {   // 内容不应大量丢失
        std::cout << "[FAIL] TXT 超长行内容异常\n";
        ++g_fail;
    }
}

// A3-8/A3-9：解包器对截断/空压缩数据必须优雅返回（不崩溃、不越界）；
// 空输入覆盖 PPMd 输入耗尽兜底（decode29 blocktype==1 分支）与 RAR5 滤波器解析入口。
static void probe_unpacker_truncated() {
    const uint8_t junk[16] = { 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
                              0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F };
    const struct { int ver; uint8_t meth; const char* tag; } cases[] = {
        { 29, 0x31, "RAR4 v29" }, { 20, 0x31, "RAR4 v20" },
        { 15, 0x31, "RAR15" },    { 50, 1,    "RAR5" },
    };
    for (const auto& c : cases) {
        for (int pass = 0; pass < 2; ++pass) {   // 0 字节 / 16 字节截断
            rarx::UnpackParams p{};
            p.unpver = c.ver; p.method = c.meth;
            p.unpacked_size = 1024; p.packed_size = pass ? sizeof(junk) : 0;
            p.dict_size = 1ull << 16; p.is_solid = false;
            rarx::RarUnpacker u;
            if (!u.init(p)) { std::cout << "[OK] " << c.tag << " init-reject\n"; continue; }
            std::vector<uint8_t> out;
            const bool ok = u.unpack(pass ? junk : nullptr, p.packed_size, out);
            std::cout << "[OK] " << c.tag << " truncated=" << p.packed_size
                      << " unpack=" << (ok ? "true" : "false")
                      << " out=" << out.size() << " err=\"" << u.error() << "\"\n";
        }
    }
}

int main(int argc, char** argv) {
    const fs::path td = argc > 1 ? fs::path(argv[1]) : fs::path("data");
    const fs::path out = argc > 2 ? fs::path(argv[2]) : plat::output_dir("debt-probe");
    std::error_code ec;
    fs::create_directories(out, ec);

    report_book("MOBI-KF8 pure",   td / "pure_kf8.azw3");
    report_book("MOBI-KF8 probe2",  td / "p3_probe2.azw3");
    report_book("MOBI-KF8 paradox", td / "The Paradox of Choice_ Why More - Barry Schwartz.azw3");
    report_book("CBZ bobby",        td / "srm" / "v0.2_sample_reading_media" / "bobby_make_believe_sample.cbz");
    report_book("CBZ elf",          td / "srm" / "v0.2_sample_reading_media" / "Elf_Receiver_Radio-Craft_August_1936.cbz");
    report_book("CBR bobby",        td / "bobby_make_believe_sample.cbr");
    report_book("CBR fake",         td / "fake_cbr_compressed.cbr");
    report_book("CHM gpu",          td / "GPU Gems 3 - Graphically Rich B - Wei Zhi.chm");
    report_book("RAR ppmd",        td / "test_read_format_rar_ppmd_lzss_conversion.rar");
    report_book("RAR5 arm-filter",   td / "test_read_format_rar5_arm.rar");
    report_book("RAR5 solid",        td / "test_read_format_rar5_multiple_files_solid.rar");
    report_book("RAR4 compress-best", td / "test_read_format_rar_compress_best.rar");

    probe_txt_long_line(out);
    probe_unpacker_truncated();

    std::cout << (g_fail == 0 ? "S2_PROBE: ALL OK" : "S2_PROBE: FAILURES=" + std::to_string(g_fail)) << "\n";
    return g_fail == 0 ? 0 : 1;
}
