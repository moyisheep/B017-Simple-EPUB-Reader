// T6 DjVu 解码专项回归（F4）
// ---------------------------------------------------------------------------
// 覆盖：
//  1) 解码器畸形输入健壮性（BZZ / JB2 / MMR / IW44 / compose / PNG）——无样本也跑；
//  2) 真实扫描样本（data/All the Mathematics You Missed ... .djvu）端到端：
//     加载、spine 页数、代表页 get_binary 出图（封面 BG44 / 正文 Sjbz+INCL /
//     空白页占位 BMP / 三层 FGbz+BG44+Sjbz），用 stb 解码 PNG/BMP 做像素统计与
//     关键区域非空断言，并把代表页导出到构建树 djvu_test_out/ 供人工核对（不入库）；
//  3) 截断 / 坏块端到端健壮性（DjVuBook::load + get_binary 不崩溃、不抛异常逃逸）；
//  4) 按需加载口径：重复取页命中缓存、连续翻页触发 LRU 淘汰仍全部可出图。
//
// 定位：argv[1] = data 目录（默认编译期 SR_DJVU_TESTDATA_DIR / 环境 SR_TESTDATA_DIR）；
//       argv[2] = PNG 导出目录（默认 SR_DJVU_TEST_OUT_DIR / 环境 SR_TEST_OUT）。
// 样本缺失时第 2/3/4 节打印 [SKIP] 并返回 0（与其他 CTest 一致），第 1 节始终执行。
#include "../Book/DjvuBook.h"
#include "../Book/DjvuCodec.h"
#include "../Book/TextUtil.h"   // bookutil::item_separator（隐藏文字层分隔符）

#include <stb_image.h>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

namespace fs = std::filesystem;

#ifndef SR_DJVU_TESTDATA_DIR
#define SR_DJVU_TESTDATA_DIR ""
#endif
#ifndef SR_DJVU_TEST_OUT_DIR
#define SR_DJVU_TEST_OUT_DIR "djvu_test_out"
#endif

static int g_failures = 0;
static int g_checks = 0;

static void check(bool cond, const std::string& msg) {
    ++g_checks;
    if (cond) {
        std::cout << "  [PASS] " << msg << "\n";
    } else {
        ++g_failures;
        std::cerr << "  [FAIL] " << msg << "  (" << __FILE__ << ":" << __LINE__ << ")\n";
    }
}

static std::vector<uint8_t> read_file_bytes(const fs::path& p) {
    std::ifstream f(p, std::ios::binary | std::ios::ate);
    if (!f) return {};
    std::streamsize n = f.tellg();
    if (n <= 0) return {};
    std::vector<uint8_t> b(static_cast<size_t>(n));
    f.seekg(0, std::ios::beg);
    f.read(reinterpret_cast<char*>(b.data()), n);
    return b;
}

static bool write_file_bytes(const fs::path& p, const std::vector<uint8_t>& b) {
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
    return f.good();
}

static bool is_png(const std::vector<uint8_t>& b) {
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    return b.size() >= 8 && std::memcmp(b.data(), sig, 8) == 0;
}
static bool is_bmp(const std::vector<uint8_t>& b) {
    return b.size() >= 2 && b[0] == 'B' && b[1] == 'M';
}

struct DecodedImg {
    int w = 0, h = 0;
    std::vector<uint8_t> rgba;
};

static bool decode_rgba(const std::vector<uint8_t>& bytes, DecodedImg& out) {
    if (bytes.empty()) return false;
    int w = 0, h = 0, comp = 0;
    stbi_uc* px = stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()),
                                         &w, &h, &comp, 4);
    if (!px) return false;
    out.w = w;
    out.h = h;
    out.rgba.assign(px, px + static_cast<size_t>(w) * h * 4);
    stbi_image_free(px);
    return true;
}

struct PixelStats {
    long long dark = 0;       // 近黑像素（墨迹）
    long long nonwhite = 0;   // 非白像素
    long long colorful = 0;   // 通道差 >30（彩色）
    double mean = 0.0;        // 平均亮度 0..255
};

static PixelStats analyze(const DecodedImg& im) {
    PixelStats s;
    const long long n = static_cast<long long>(im.w) * im.h;
    long long sum = 0;
    for (int y = 0; y < im.h; ++y) {
        for (int x = 0; x < im.w; ++x) {
            const uint8_t* p = &im.rgba[(static_cast<size_t>(y) * im.w + x) * 4];
            int r = p[0], g = p[1], b = p[2];
            sum += r + g + b;
            if (r < 100 && g < 100 && b < 100) ++s.dark;
            if (r < 245 || g < 245 || b < 245) ++s.nonwhite;
            int mx = std::max({r, g, b});
            int mn = std::min({r, g, b});
            if (mx - mn > 30) ++s.colorful;
        }
    }
    s.mean = n ? static_cast<double>(sum) / (3.0 * n) : 0.0;
    return s;
}

// 中央区域（比例坐标）近黑像素数——验证正文墨迹确实落在页面关键区。
static long long central_dark(const DecodedImg& im, double x0, double x1,
                              double y0, double y1) {
    int xa = static_cast<int>(im.w * x0), xb = static_cast<int>(im.w * x1);
    int ya = static_cast<int>(im.h * y0), yb = static_cast<int>(im.h * y1);
    xa = std::max(0, std::min(xa, im.w)); xb = std::max(0, std::min(xb, im.w));
    ya = std::max(0, std::min(ya, im.h)); yb = std::max(0, std::min(yb, im.h));
    long long c = 0;
    for (int y = ya; y < yb; ++y)
        for (int x = xa; x < xb; ++x) {
            const uint8_t* p = &im.rgba[(static_cast<size_t>(y) * im.w + x) * 4];
            if (p[0] < 100 && p[1] < 100 && p[2] < 100) ++c;
        }
    return c;
}

// ---------------- 第 1 节：解码器畸形输入健壮性（无样本依赖） ----------------
static void section_codec_robustness() {
    std::cout << "\n== [1] codec malformed-input robustness ==\n";
    const std::vector<uint8_t> empty;
    const std::vector<uint8_t> garbage(64, 0xAB);

    auto run_no_crash = [](const char* name, auto&& fn) {
        bool rejected = false;
        try {
            fn();
        } catch (const djc::DjVuCodecError&) {
            rejected = true;
        } catch (const std::exception& e) {
            rejected = true;
            std::cerr << "    (std::exception) " << name << ": " << e.what() << "\n";
        } catch (...) {
            rejected = true;
        }
        std::cout << "  - " << name << ": completed"
                  << (rejected ? " (rejected)" : " (clean return)") << "\n";
    };

    run_no_crash("bzz_decode empty", [&] { djc::bzz_decode(empty.data(), 0); });
    run_no_crash("bzz_decode garbage", [&] { djc::bzz_decode(garbage.data(), garbage.size()); });
    run_no_crash("jb2_decode_dict empty", [&] {
        djc::JB2Content d; djc::jb2_decode_dict(empty.data(), 0, d);
    });
    run_no_crash("jb2_decode_image garbage", [&] {
        djc::JB2Content im; djc::jb2_decode_image(garbage.data(), garbage.size(), im, nullptr, false);
    });
    run_no_crash("mmr_decode empty", [&] {
        int w = 0, h = 0; std::vector<uint8_t> m;
        djc::mmr_decode(empty.data(), 0, w, h, m);
    });

    // 确定性坏头：MMR magic 错误必须抛 DjVuCodecError。
    {
        std::vector<uint8_t> bad(16, 0);
        std::memcpy(bad.data(), "XXXX", 4);
        int w = 0, h = 0; std::vector<uint8_t> m;
        bool rejected = false;
        try { djc::mmr_decode(bad.data(), bad.size(), w, h, m); }
        catch (const djc::DjVuCodecError&) { rejected = true; }
        check(rejected, "mmr bad magic rejected");
    }
    // MMR 尺寸非法（magic 正确但 w/h=0）。
    {
        std::vector<uint8_t> bad(16, 0);
        bad[0] = 0x4D; bad[1] = 0x4D; bad[2] = 0x52; bad[3] = 0x00;  // "MMR\0"
        int w = 0, h = 0; std::vector<uint8_t> m;
        bool rejected = false;
        try { djc::mmr_decode(bad.data(), bad.size(), w, h, m); }
        catch (const djc::DjVuCodecError&) { rejected = true; }
        check(rejected, "mmr zero dimensions rejected");
    }

    // IW44 入口校验。
    run_no_crash("iw44 decode empty", [&] {
        djc::IW44Decoder d(true); d.decode_chunk(empty.data(), 0);
    });
    {
        djc::IW44Decoder d(true);
        bool rejected = false;
        try { uint8_t c = 0; d.decode_chunk(&c, 1); }
        catch (const djc::DjVuCodecError&) { rejected = true; }
        check(rejected, "iw44 chunk too small rejected");
    }
    {
        uint8_t c[2] = {1, 0};  // serial 不匹配（期望 0）
        djc::IW44Decoder d(true);
        bool rejected = false;
        try { d.decode_chunk(c, 2); } catch (const djc::DjVuCodecError&) { rejected = true; }
        check(rejected, "iw44 wrong serial rejected");
    }
    {
        uint8_t c[3] = {0, 0, 1};  // serial0 头截断
        djc::IW44Decoder d(true);
        bool rejected = false;
        try { d.decode_chunk(c, 3); } catch (const djc::DjVuCodecError&) { rejected = true; }
        check(rejected, "iw44 truncated header rejected");
    }
    {
        // major 版本不兼容（major&0x7f != 1）
        std::vector<uint8_t> c = {0, 0, 0, 99, 0, 16, 0, 16, 0};
        djc::IW44Decoder d(true);
        bool rejected = false;
        try { d.decode_chunk(c.data(), c.size()); }
        catch (const djc::DjVuCodecError&) { rejected = true; }
        check(rejected, "iw44 incompatible version rejected");
    }
    {
        djc::IW44Decoder d(true);
        std::vector<uint8_t> rgb; int w = 0, h = 0;
        bool rejected = false;
        try { d.render(rgb, w, h); } catch (const djc::DjVuCodecError&) { rejected = true; }
        check(rejected, "iw44 render-before-decode rejected");
    }
    {
        // 合法的最小空 IW44 首块（16x16，minor=2，crcdelay=0，slices=0）。
        std::vector<uint8_t> c = {0, 0, 1, 2, 0, 16, 0, 16, 0};
        djc::IW44Decoder d(true);
        d.decode_chunk(c.data(), c.size());
        std::vector<uint8_t> rgb; int w = 0, h = 0;
        d.render(rgb, w, h);
        check(w == 16 && h == 16 && rgb.size() == static_cast<size_t>(16) * 16 * 3,
              "iw44 minimal empty chunk renders 16x16 RGB");
    }

    // compose 尺寸校验 + 空层白底 + PNG 编码。
    {
        djc::PageLayers L; L.width = 0; L.height = 10;
        bool rejected = false;
        try { djc::compose_page(L); } catch (const djc::DjVuCodecError&) { rejected = true; }
        check(rejected, "compose zero width rejected");
    }
    {
        djc::PageLayers L; L.width = 8; L.height = 8;
        std::vector<uint8_t> rgba = djc::compose_page(L);
        bool white = rgba.size() == 8 * 8 * 4 && rgba[0] == 255 && rgba[3] == 255;
        check(white, "compose empty layers -> opaque white 8x8");
        std::vector<uint8_t> png = djc::rgba_to_png(rgba, 8, 8, 1600);
        check(is_png(png), "rgba_to_png emits PNG signature");
    }
}

// ---------------- 第 2 节：真实样本端到端 ----------------
static const char* kSampleName =
    "All the Mathematics You Missed - Garrity T.A., Pedersen L. -.djvu";

static void section_real_sample(const fs::path& sample, const fs::path& out_dir) {
    std::cout << "\n== [2] real sample end-to-end: " << sample.filename().string() << " ==\n";
    if (!fs::exists(sample)) {
        std::cout << "  [SKIP] sample not found: " << sample.string() << "\n";
        return;
    }

    DjVuBook book;
    bool loaded = false;
    try { loaded = book.load(sample.string()); }
    catch (const std::exception& e) {
        std::cerr << "  [FAIL] load threw: " << e.what() << "\n";
    }
    check(loaded, "DjVuBook::load real sample");
    if (!loaded) return;

    const size_t npages = book.get_spine().size();
    std::cout << "  info: spine pages = " << npages << "\n";
    check(npages >= 300, "spine page count >= 300 (observed " + std::to_string(npages) + ")");
    check(!book.get_version().empty(), "version non-empty: " + book.get_version());
    check(!book.get_title().empty(), "title fallback non-empty");

    // 代表页（1 基）：封面 BG44 / 正文 Sjbz+INCL / 空白占位 / 三层 FGbz+BG44+Sjbz / 后部正文。
    struct Probe { int page; const char* label; bool expect_png; };
    const Probe probes[] = {
        {1,   "cover BG44",            true},
        {2,   "text Sjbz+INCL",        true},
        {3,   "blank INFO-only",      false},  // 占位 BMP
        {14,  "text Sjbz+INCL",        true},
        {100, "text Sjbz+INCL",        true},
        {171, "composite FGbz+BG44",   true},
        {376, "last page",             true},
    };

    for (const Probe& pr : probes) {
        if (pr.page < 1 || static_cast<size_t>(pr.page) > npages) {
            std::cout << "  [SKIP] page " << pr.page << " out of range\n";
            continue;
        }
        const std::string url = "#page=" + std::to_string(pr.page);
        std::vector<uint8_t> bytes;
        try { bytes = book.get_binary("", url); }
        catch (const std::exception& e) {
            check(false, std::string("get_binary page ") + std::to_string(pr.page) +
                         " threw: " + e.what());
            continue;
        }
        bool magic_ok = is_png(bytes) || is_bmp(bytes);
        check(!bytes.empty() && magic_ok,
              "page " + std::to_string(pr.page) + " (" + pr.label + ") returns PNG/BMP bytes");

        DecodedImg img;
        if (decode_rgba(bytes, img)) {
            PixelStats st = analyze(img);
            std::cout << "    page " << pr.page << " " << img.w << "x" << img.h
                      << " dark=" << st.dark << " nonwhite=" << st.nonwhite
                      << " colorful=" << st.colorful << " mean=" << st.mean << "\n";
            // DjvuBook::DJVU_PNG_MAX_DIM = 2400（2026-12 为清晰度上调；旧 1600 断言随之过期）。
            constexpr int kPngMaxDim = 2400;
            check(img.w > 0 && img.h > 0 && img.w <= kPngMaxDim && img.h <= kPngMaxDim,
                  "page " + std::to_string(pr.page) + " decoded dims within 2400");

            // 导出到构建树（不入库），供人工核对。
            const char* ext = is_png(bytes) ? ".png" : ".bmp";
            fs::path outp = out_dir / ("page_" + std::to_string(pr.page) + ext);
            write_file_bytes(outp, bytes);

            if (pr.page == 1) {
                // 封面：应有大量非白像素（BG44 图像），且含彩色或墨迹。
                check(st.nonwhite > 1000, "cover page1 non-white pixels > 1000");
                check(st.colorful > 100 || st.dark > 500,
                      "cover page1 has color imagery or dark ink");
            } else if (pr.page == 2) {
                // 正文页：墨迹充足且中央正文区非空（关键区域断言）。
                check(st.dark > 300, "text page2 dark ink pixels > 300");
                long long cd = central_dark(img, 0.20, 0.80, 0.20, 0.80);
                check(cd > 50, "text page2 central region dark pixels > 50");
            } else if (pr.page == 171) {
                // 三层合成页：背景 + 调色板/掩码，整体非白且有墨迹或彩色。
                check(st.nonwhite > 1000, "composite page171 non-white pixels > 1000");
                check(st.dark > 300 || st.colorful > 100,
                      "composite page171 has ink or palette color");
            } else if (pr.page == 3) {
                // 无图像块/无文本层的空白页：与 DjVuLibre 一致输出白底 PNG
                //（旧实现退化为“解码失败”占位 BMP）。
                check(is_png(bytes), "blank page3 renders white PNG (not placeholder BMP)");
                check(st.nonwhite == 0 && st.mean > 250,
                      "blank page3 is a clean white page");
            }
        } else {
            check(false, "page " + std::to_string(pr.page) + " stb decode failed");
        }
    }

    // HTML 覆盖层：正文页应生成 <img class="djvu-page">。
    {
        std::string html = book.get_string("#page=2");
        check(html.find("djvu-page") != std::string::npos &&
              html.find("<img") != std::string::npos,
              "get_string('#page=2') contains djvu-page <img> overlay");
    }

    // 按需加载 / 缓存：重复取页返回相同字节（缓存命中）。
    {
        std::vector<uint8_t> a = book.get_binary("", "#page=2");
        std::vector<uint8_t> b = book.get_binary("", "#page=2");
        check(!a.empty() && a == b, "repeated get_binary page2 returns identical cached bytes");
    }
    // 连续翻页（超过 LRU 容量 6 页）触发淘汰，全部仍可出图、不崩溃。
    {
        bool all_ok = true;
        for (int p = 1; p <= 12; ++p) {
            std::vector<uint8_t> v = book.get_binary("", "#page=" + std::to_string(p));
            if (v.empty() || !(is_png(v) || is_bmp(v))) all_ok = false;
        }
        check(all_ok, "sequential pages 1..12 all decode after LRU eviction");
    }
}

// ---------------- 第 2.1 节：按需随机读（整文件不再常驻） ----------------
// 判据：打开一本多 MB 的 DjVu，常驻集增量必须显著小于文件本身（改前 = 整本读入）。
// 反向自证两件：① 样本确实多 MB；② 打开后页码/HTML 拿得到（不是"没打开所以内存小"）。
static long rss_kb_now() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc)))
        return static_cast<long>(pmc.WorkingSetSize / 1024);
    return -1;
#else
    std::FILE* f = std::fopen("/proc/self/status", "r");
    if (!f) return -1;
    char key[64];
    long val = -1;
    char line[256];
    while (std::fgets(line, sizeof(line), f)) {
        if (std::sscanf(line, "%63[^:]: %ld kB", key, &val) == 2 &&
            std::strcmp(key, "VmRSS") == 0)
            break;
    }
    std::fclose(f);
    return val;
#endif
}

static void section_random_access(const fs::path& sample) {
    std::cout << "\n== [2.1] on-demand random access (no whole-file resident) ==\n";
    if (!fs::exists(sample)) {
        std::cout << "[SKIP] sample missing: " << sample.string() << "\n";
        return;
    }
    std::error_code ec;
    const uintmax_t file_bytes = fs::file_size(sample, ec);
    const long rss_base = rss_kb_now();
    DjVuBook book;
    const bool loaded = book.load(sample.string());
    const long rss_open = rss_kb_now();
    const long long delta_kb = static_cast<long long>(rss_open) - static_cast<long long>(rss_base);
    std::printf("  file=%.2fMB rss_base=%ldKB rss_open=%ldKB delta=%lldKB\n",
                static_cast<double>(file_bytes) / 1048576.0, rss_base, rss_open, delta_kb);
    check(loaded, "random-access: load real sample");
    check(file_bytes > 3u * 1024u * 1024u,
          "sample is a multi-MB book (" + std::to_string(file_bytes) + " bytes)");
    // 预算 = 文件大小的 1/2：整本读入必然越界（改前 delta ≈ 文件大小），解析索引只占零头。
    const long long budget_kb = static_cast<long long>(file_bytes / 1024 / 2);
    check(delta_kb >= 0 && delta_kb < budget_kb,
          "open RSS delta < file/2 (delta=" + std::to_string(delta_kb) + "KB, budget=" +
              std::to_string(budget_kb) + "KB)");
    // 反向自证：书真的解析了（否则"内存小"可能只是没打开）。
    const std::string html = book.get_string("#page=2");
    check(!html.empty() && html.find("djvu-page") != std::string::npos,
          "book really parsed after random-access open (#page=2 html non-empty)");
}

// ---------------- 第 2.2 节：像素面直通（page_rgba，去 PNG 往返） ----------------
// 判据：① 同一页直出的像素面与「get_binary 的 PNG 解回 RGBA」**逐字节相等**（去往返不改像素）；
//      ② 直出图的墨迹量不为 0（不是空图冒充）；③ 反向自证：非法页号/非页 URL 必须返回 false。
static void section_page_rgba(const fs::path& sample, const fs::path& out_dir) {
    std::cout << "\n== [2.2] page_rgba direct pixel face (no PNG round-trip) ==\n";
    if (!fs::exists(sample)) {
        std::cout << "[SKIP] sample missing: " << sample.string() << "\n";
        return;
    }
    DjVuBook book;
    if (!book.load(sample.string())) {
        check(false, "page_rgba: load sample");
        return;
    }

    DecodedImg direct;
    {
        std::vector<uint8_t> rgba;
        int w = 0, h = 0;
        const bool ok = book.page_rgba("#page=1", 0, rgba, w, h);
        check(ok, "page_rgba page1 returns pixels");
        if (ok) {
            direct.w = w;
            direct.h = h;
            direct.rgba = std::move(rgba);
        }
    }
    const PixelStats s = analyze(direct);
    check(direct.w > 0 && direct.h > 0 && s.nonwhite > 1000,
          "page_rgba page1 non-white pixels > 1000 (observed " + std::to_string(s.nonwhite) +
              ", " + std::to_string(direct.w) + "x" + std::to_string(direct.h) + ")");

    const std::vector<uint8_t> png = book.get_binary("", "#page=1");
    DecodedImg via_png;
    const bool dec = decode_rgba(png, via_png);
    check(dec, "page1 get_binary PNG decodes via stb");
    check(dec && via_png.w == direct.w && via_png.h == direct.h,
          "page_rgba dims match PNG path (" + std::to_string(direct.w) + "x" +
              std::to_string(direct.h) + " vs " + std::to_string(via_png.w) + "x" +
              std::to_string(via_png.h) + ")");
    size_t diff = 0;
    if (dec && via_png.rgba.size() == direct.rgba.size()) {
        for (size_t i = 0; i < direct.rgba.size(); ++i)
            if (direct.rgba[i] != via_png.rgba[i]) ++diff;
    } else if (dec) {
        diff = direct.rgba.size();
    }
    std::printf("  byte-compare: rgba_bytes=%zu diff=%zu\n", direct.rgba.size(), diff);
    check(dec && via_png.rgba == direct.rgba,
          "page_rgba pixels byte-identical to PNG round-trip (see byte-compare line)");

    // 正文页（Sjbz 掩膜）也要出得了墨迹——封面是纯 BG44，不能代表正文路径。
    {
        std::vector<uint8_t> rgba;
        int w = 0, h = 0;
        const bool ok = book.page_rgba("#page=2", 0, rgba, w, h);
        DecodedImg text_page;
        if (ok) {
            text_page.w = w;
            text_page.h = h;
            text_page.rgba = std::move(rgba);
        }
        const PixelStats st = analyze(text_page);
        check(ok && st.dark > 300,
              "page_rgba text page2 has ink (dark=" + std::to_string(st.dark) + ")");
        std::error_code ec;
        fs::create_directories(out_dir, ec);
        std::ofstream f(out_dir / "page_rgba_p2.ppm", std::ios::binary);
        if (f && text_page.w > 0) {
            f << "P6\n" << text_page.w << " " << text_page.h << "\n255\n";
            for (size_t i = 0; i + 3 < text_page.rgba.size(); i += 4)
                f.write(reinterpret_cast<const char*>(&text_page.rgba[i]), 3);
        }
    }

    // 按需尺寸：目标 900 时长边≈900、宽高比不变、墨迹量不为 0（不是空图冒充）。
    {
        std::vector<uint8_t> rgba;
        int w = 0, h = 0;
        const bool ok = book.page_rgba("#page=2", 900, rgba, w, h);
        DecodedImg scaled;
        if (ok) {
            scaled.w = w;
            scaled.h = h;
            scaled.rgba = std::move(rgba);
        }
        const int long_side = std::max(scaled.w, scaled.h);
        check(ok && std::abs(long_side - 900) <= 1,
              "target 900 gives long side ~900 (observed " + std::to_string(long_side) + ")");
        check(ok && scaled.w < direct.w && scaled.h < via_png.h,
              "target 900 smaller than default size (" + std::to_string(scaled.w) + "x" +
                  std::to_string(scaled.h) + ")");
        const double ar_default = double(via_png.w) / double(via_png.h);
        const double ar_small = double(scaled.w) / double(scaled.h);
        check(ok && std::abs(ar_default - ar_small) < 0.01,
              "aspect ratio preserved at target 900 (" + std::to_string(ar_small) + ")");
        const PixelStats scaled_stats = analyze(scaled);
        check(ok && scaled_stats.dark > 100,
              "target-900 page2 still has ink (dark=" + std::to_string(scaled_stats.dark) + ")");
    }

    // 反向自证：越界页号与非页 URL 必须被拒（不能拿上一页像素冒充）。
    {
        std::vector<uint8_t> rgba;
        int w = 0, h = 0;
        const bool bad_page = book.page_rgba("#page=99999", 0, rgba, w, h);
        check(!bad_page && rgba.empty() && w == 0 && h == 0,
              "page_rgba rejects out-of-range page (#page=99999)");
        const bool not_page = book.page_rgba("#chapter=1", 0, rgba, w, h);
        check(!not_page && rgba.empty(), "page_rgba rejects non-page url (#chapter=1)");
    }

    // 同一页两条通道的耗时对照（冷页、同一本书、同一进程；数字仅打印，不作阈值断言）。
    {
        auto ms = [](std::chrono::steady_clock::time_point a,
                     std::chrono::steady_clock::time_point b) {
            return std::chrono::duration<double, std::milli>(b - a).count();
        };
        // 取三页**从未被本节前文解过**的页（1–12 已被 LRU 穿越段碰过，会拿到缓存命中数）
        for (int pg = 300; pg <= 302; ++pg) {
            const std::string url = "#page=" + std::to_string(pg);
            std::vector<uint8_t> rgba;
            int w = 0, h = 0;
            // 冷掉两条通道的缓存：用不同页交替顺序，先测直出，再测 PNG 往返。
            const auto t0 = std::chrono::steady_clock::now();
            const bool ok_direct = book.page_rgba(url, 0, rgba, w, h);
            const auto t1 = std::chrono::steady_clock::now();
            const std::vector<uint8_t> png = book.get_binary("", url);
            const auto t2 = std::chrono::steady_clock::now();
            DecodedImg via_png;
            const bool ok_png = decode_rgba(png, via_png);
            const auto t3 = std::chrono::steady_clock::now();
            if (!ok_direct || !ok_png) continue;
            std::printf("  TIMING| page%d direct_rgba=%.1fms png_roundtrip=%.1fms (png_bytes=%.1fms)\n",
                        pg, ms(t0, t1), ms(t1, t3), ms(t1, t2));
        }
    }
}

// ---------------- 第 2.5 节：渐进解码计时 + 首块/全块像素一致性 ----------------
// 冷页 get_binary → 预览图；再次 get_binary → 补全图。两图结构一致仅清晰度差。
// 计时口径：test_djvu_decode 逐页 PNG 的 mtime 差与本节 TIMING 行互补。
static void section_progressive_timing(const fs::path& sample, const fs::path& out_dir) {
    std::cout << "\n== [2.5] progressive decode timing + pixel consistency ==\n";
    if (!fs::exists(sample)) {
        std::cout << "  [SKIP] sample not found\n";
        return;
    }
    using clock = std::chrono::steady_clock;
    auto ms = [](clock::time_point a, clock::time_point b) {
        return std::chrono::duration<double, std::milli>(b - a).count();
    };

    DjVuBook book;
    if (!book.load(sample.string())) {
        check(false, "progressive timing: load sample");
        return;
    }
    // 冷页首显（封面 BG44 彩页，最坏项）
    auto t0 = clock::now();
    std::vector<uint8_t> preview = book.get_binary("", "#page=1");
    auto t1 = clock::now();
    // 再次取同页（余块补全路径）
    std::vector<uint8_t> full = book.get_binary("", "#page=1");
    auto t2 = clock::now();
    const double first_ms = ms(t0, t1);
    const double refine_ms = ms(t1, t2);
    write_file_bytes(out_dir / "perf_page1_preview.png", preview);
    write_file_bytes(out_dir / "perf_page1_full.png", full);

    DecodedImg a, b;
    bool decoded = decode_rgba(preview, a) && decode_rgba(full, b);
    check(decoded, "preview/full PNG decode via stb");
    if (decoded) {
        check(a.w > 0 && b.w > 0 &&
              std::fabs(double(a.w) / a.h - double(b.w) / b.h) < 0.02,
              "preview/full same aspect ratio (preview is lower resolution)");
        // 16x16 盒式降采样后比较亮度：结构一致时相关性高、平均绝对差小。
        constexpr int G = 16;
        double sa = 0, sb = 0, saa = 0, sbb = 0, sab = 0, sad = 0;
        for (int gy = 0; gy < G; ++gy) {
            for (int gx = 0; gx < G; ++gx) {
                auto luma = [&](const DecodedImg& im) {
                    long long sum = 0, cnt = 0;
                    int x0 = gx * im.w / G, x1 = std::max(x0 + 1, (gx + 1) * im.w / G);
                    int y0 = gy * im.h / G, y1 = std::max(y0 + 1, (gy + 1) * im.h / G);
                    for (int y = y0; y < y1; ++y)
                        for (int x = x0; x < x1; ++x) {
                            const uint8_t* p = &im.rgba[(static_cast<size_t>(y) * im.w + x) * 4];
                            sum += (p[0] * 77 + p[1] * 150 + p[2] * 29) / 256;
                            ++cnt;
                        }
                    return double(sum) / cnt;
                };
                double va = luma(a), vb = luma(b);
                sa += va; sb += vb; saa += va * va; sbb += vb * vb; sab += va * vb;
                sad += std::fabs(va - vb);
            }
        }
        const int n = G * G;
        double cov = sab / n - (sa / n) * (sb / n);
        double va = saa / n - (sa / n) * (sa / n);
        double vb = sbb / n - (sb / n) * (sb / n);
        double corr = (va > 1 && vb > 1) ? cov / std::sqrt(va * vb) : 1.0;
        std::cout << "    preview/full luma corr=" << corr
                  << " mean_abs_diff=" << sad / n << "\n";
        check(corr > 0.75, "preview/full structure correlates (>0.75)");
    }

    // 12 页顺序翻页总时长（冷书，覆盖 LRU 容量）
    DjVuBook seq;
    if (seq.load(sample.string())) {
        auto t3 = clock::now();
        bool ok = true;
        for (int p = 1; p <= 12; ++p) {
            std::vector<uint8_t> v = seq.get_binary("", "#page=" + std::to_string(p));
            if (v.empty()) ok = false;
        }
        auto t4 = clock::now();
        const double seq_ms = ms(t3, t4);
        std::cout << "TIMING| first_page_ms=" << first_ms
                  << " refine_page_ms=" << refine_ms
                  << " seq12_ms=" << seq_ms << "\n";
        check(ok, "12-page cold sequence all pages returned bytes");
    }
}

// ---------------- 第 3 节：截断 / 坏块端到端健壮性 ----------------
// IFF 块标识（4 字节）追加：不能写 "FORM" + 4 —— 跨越合并字符串字面量的指针运算
// 属 UB，MSVC 可能把 +4 折叠到另一个等价字面量对象上，得到首尾颠倒的区间，
// Debug 迭代器会以 "transposed pointer range" 断言中止（2026-12-18 djvu_decode 失败根因）。
static void append_tag(std::vector<uint8_t>& dst, const char* tag) {
    for (int i = 0; i < 4; ++i) dst.push_back(static_cast<uint8_t>(tag[i]));
}

static void section_corruption(const fs::path& sample, const fs::path& out_dir) {
    std::cout << "\n== [3] truncation / bad-block end-to-end robustness ==\n";
    if (!fs::exists(sample)) {
        std::cout << "  [SKIP] sample not found: " << sample.string() << "\n";
        return;
    }
    const std::vector<uint8_t> full = read_file_bytes(sample);
    if (full.empty()) {
        check(false, "read sample bytes");
        return;
    }

    // 3a) 多种截断长度：load 与 get_binary 均不得崩溃 / 异常逃逸。
    const size_t cuts[] = {16, 64, 256, 1024, 4096, 65536, full.size() / 2};
    int trunc_ok = 0;
    for (size_t cut : cuts) {
        if (cut > full.size()) continue;
        fs::path tmp = out_dir / ("trunc_" + std::to_string(cut) + ".djvu");
        std::vector<uint8_t> prefix(full.begin(), full.begin() + cut);
        if (!write_file_bytes(tmp, prefix)) continue;
        bool no_crash = true;
        try {
            DjVuBook b;
            if (b.load(tmp.string())) {
                size_t n = b.get_spine().size();
                for (size_t p = 1; p <= std::min<size_t>(n, 3); ++p) {
                    std::vector<uint8_t> v = b.get_binary("", "#page=" + std::to_string(p));
                    (void)v;
                    std::string h = b.get_string("#page=" + std::to_string(p));
                    (void)h;
                }
            }
        } catch (...) {
            no_crash = false;
        }
        if (no_crash) ++trunc_ok;
        check(no_crash, "truncated file len=" + std::to_string(cut) + " handled without crash");
    }
    check(trunc_ok == static_cast<int>(std::size(cuts)), "all truncation lengths survived");

    // 3b) 手工构造：FORM:DJVM > FORM:DJVU(INFO + 垃圾 Sjbz)，解码失败须回退占位图。
    {
        auto be32 = [](uint32_t v) {
            return std::vector<uint8_t>{uint8_t(v >> 24), uint8_t(v >> 16),
                                         uint8_t(v >> 8), uint8_t(v)};
        };
        auto chunk = [&](const char* id, const std::vector<uint8_t>& data) {
            std::vector<uint8_t> c;
            append_tag(c, id);
            auto sz = be32(static_cast<uint32_t>(data.size()));
            c.insert(c.end(), sz.begin(), sz.end());
            c.insert(c.end(), data.begin(), data.end());
            if (data.size() & 1) c.push_back(0);
            return c;
        };
        // INFO: w=100 h=100 dpi=300 ver=88 flags=2
        std::vector<uint8_t> info = {0, 100, 0, 100, 1, 44, 88, 2};
        std::vector<uint8_t> bad_sjbz(48, 0x5A);
        std::vector<uint8_t> page_body;
        auto ci = chunk("INFO", info); page_body.insert(page_body.end(), ci.begin(), ci.end());
        auto cs = chunk("Sjbz", bad_sjbz); page_body.insert(page_body.end(), cs.begin(), cs.end());
        // 组装 FORM:DJVU
        std::vector<uint8_t> form_djvu;
        append_tag(form_djvu, "FORM");
        auto fsz = be32(static_cast<uint32_t>(4 + page_body.size()));
        form_djvu.insert(form_djvu.end(), fsz.begin(), fsz.end());
        append_tag(form_djvu, "DJVU");
        form_djvu.insert(form_djvu.end(), page_body.begin(), page_body.end());

        std::vector<uint8_t> djvm_body;
        djvm_body.insert(djvm_body.end(), form_djvu.begin(), form_djvu.end());
        std::vector<uint8_t> top;
        append_tag(top, "FORM");
        auto tsz = be32(static_cast<uint32_t>(4 + djvm_body.size()));
        top.insert(top.end(), tsz.begin(), tsz.end());
        append_tag(top, "DJVM");
        top.insert(top.end(), djvm_body.begin(), djvm_body.end());

        fs::path bad = out_dir / "bad_chunk.djvu";
        write_file_bytes(bad, top);

        bool ok = false;
        try {
            DjVuBook b;
            ok = b.load(bad.string());
            if (ok) {
                std::vector<uint8_t> v = b.get_binary("", "#page=1");
                check(!v.empty() && (is_png(v) || is_bmp(v)),
                      "garbage Sjbz page falls back to placeholder image");
            }
        } catch (...) {
            ok = false;
        }
        check(ok, "crafted bad-chunk DJVM loads without crash");
    }
}

// ---------------- 第 0 节：隐藏文字层分隔符推断（D3） ----------------
// DjVu 隐藏文字层是逐词绝对定位 span、源码无空白节点；复制时靠这条纯函数
// 还原词间空格与换行。断言分别锁：同行有间隙->空格、紧贴->无、换行->换行符、
// 已有空白->不重复、行高未知->不加。
static void section_text_separator() {
    std::cout << "\n== [0] hidden text layer separator ==\n";
    check(bookutil::item_separator(100, 100, 30, 19, 137, 100, 20, 19, 'a') == ' ',
          "gap on same row -> space");
    check(bookutil::item_separator(100, 100, 30, 19, 130, 100, 20, 19, 'a') == '\0',
          "touching boxes -> no separator");
    check(bookutil::item_separator(100, 100, 30, 19, 100, 132, 20, 19, 'a') == '\n',
          "next row -> newline");
    check(bookutil::item_separator(100, 100, 30, 19, 140, 100, 20, 19, ' ') == '\0',
          "existing space suppresses extra separator");
    check(bookutil::item_separator(100, 100, 30, 19, 140, 100, 20, 19, 0) == '\0',
          "empty text suppresses separator");
    check(bookutil::item_separator(0, 0, 0, 0, 50, 0, 10, 0, 'a') == '\0',
          "unknown row height -> no separator");
}

int main(int argc, char** argv) {
    std::string testdata_dir = SR_DJVU_TESTDATA_DIR;
    std::string out_dir = SR_DJVU_TEST_OUT_DIR;
    if (const char* env = std::getenv("SR_TESTDATA_DIR")) {
        if (*env) testdata_dir = env;
    }
    if (const char* env = std::getenv("SR_TEST_OUT")) {
        if (*env) out_dir = env;
    }
    if (argc > 1) testdata_dir = argv[1];
    if (argc > 2) out_dir = argv[2];

    std::cout << "DjVu decode T6 test\n  testdata: " << testdata_dir
              << "\n  out:      " << out_dir << "\n";

    std::error_code ec;
    fs::create_directories(out_dir, ec);

    section_text_separator();
    section_codec_robustness();

    fs::path sample = fs::path(testdata_dir) / kSampleName;
    section_random_access(sample);
    section_real_sample(sample, out_dir);
    section_page_rgba(sample, out_dir);
    section_progressive_timing(sample, out_dir);
    section_corruption(sample, out_dir);

    std::cout << "\n== summary: " << g_checks << " checks, " << g_failures << " failures ==\n";
    return g_failures == 0 ? 0 : 1;
}
