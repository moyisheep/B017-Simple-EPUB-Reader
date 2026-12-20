// test_image_cache_probe.cpp —— 解码图缓存的按字节上界取证（SIMP-26）
//
// 为什么单独一个探针：`memory_bench` 走 Book::get_string，只碰文本缓存；
// 两处**解码图缓存**（`html-image` / `sdl-image`）只有真正"取图并画"的路径才会填。
// 本探针直接驱动 `render::create_sdl_target()` 的 `get_image()`：
//   * 注入一张内存里现生成的大 BMP，每张解码后 RGBA = width×height×4；
//   * 连取 N 个不同 URL（每个 URL 一张 2000×3000 的图，单张 24MB RGBA）；
//   * 每次取完采一次 RSS，最后打印 `sdl-image` 缓存的 bytes/cap/命中/淘汰。
//
// 口径：改前 = `SR_MEM_BUDGET_MB=0`（无界 → N 张全留），改后 = 默认额度（按字节淘汰）。
// 用法：image_cache_probe [N] [width] [height]
#include "MemoryBudget.h"
#include "RenderInterfaces.h"
#include "SdlBackend.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#else
#include <unistd.h>
#endif

namespace {

long rss_kb(bool peak) {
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
    char line[256];
    long val = -1;
    while (std::fgets(line, sizeof(line), f)) {
        if ((peak && std::strncmp(line, "VmHWM:", 6) == 0) ||
            (!peak && std::strncmp(line, "VmRSS:", 6) == 0)) {
            if (std::sscanf(line + 6, "%ld", &val) == 1) break;
        }
    }
    std::fclose(f);
    return val;
#endif
}

// 内存里现生成一张 w×h 的 24 位 BMP（底朝上、行对齐 4 字节）。
// 用 BMP 而不是 PNG：无需编码器、几行就够，stb_image 解 BMP 路径与 JPEG/PNG 同一入口。
std::vector<std::uint8_t> make_bmp(int w, int h) {
    const int row_bytes = (w * 3 + 3) & ~3;
    const std::size_t pixel_bytes = static_cast<std::size_t>(row_bytes) * static_cast<std::size_t>(h);
    std::vector<std::uint8_t> out(54 + pixel_bytes, 0);
    out[0] = 'B'; out[1] = 'M';
    const std::uint32_t file_size = static_cast<std::uint32_t>(out.size());
    std::memcpy(&out[2], &file_size, 4);
    const std::uint32_t data_off = 54;
    std::memcpy(&out[10], &data_off, 4);
    const std::uint32_t dib_size = 40;
    std::memcpy(&out[14], &dib_size, 4);
    const std::int32_t bw = w, bh = h;
    std::memcpy(&out[18], &bw, 4);
    std::memcpy(&out[22], &bh, 4);
    const std::uint16_t planes = 1, bpp = 24;
    std::memcpy(&out[26], &planes, 2);
    std::memcpy(&out[28], &bpp, 2);
    const std::uint32_t raw = static_cast<std::uint32_t>(pixel_bytes);
    std::memcpy(&out[34], &raw, 4);
    // 像素：BGR，画个斜向渐变让内容非平凡（避免"全白也算解码成功"的假阳性）
    for (int y = 0; y < h; ++y) {
        std::uint8_t* row = out.data() + 54 + static_cast<std::size_t>(y) * row_bytes;
        for (int x = 0; x < w; ++x) {
            row[x * 3 + 0] = static_cast<std::uint8_t>((x + y) & 0xFF);
            row[x * 3 + 1] = static_cast<std::uint8_t>((x * 2) & 0xFF);
            row[x * 3 + 2] = static_cast<std::uint8_t>((y * 2) & 0xFF);
        }
    }
    return out;
}

}  // namespace

int main(int argc, char** argv) {
    const int count = argc > 1 ? std::atoi(argv[1]) : 8;
    const int width = argc > 2 ? std::atoi(argv[2]) : 2000;
    const int height = argc > 3 ? std::atoi(argv[3]) : 3000;

    const mem::MemoryBudget& budget = mem::MemoryBudget::instance();
    std::printf("budget,enabled=%d,limit_kb=%zu\n", budget.enabled() ? 1 : 0,
                budget.limit() / 1024);
    std::printf("image,count=%d,size=%dx%d,rgba_mb=%.1f\n", count, width, height,
                double(width) * height * 4.0 / (1024.0 * 1024.0));
    std::printf("column,index,rss_kb,rss_peak_kb,img_w,img_h,ok\n");

    auto target = render::create_sdl_target(800, 600);
    if (!target) {
        std::fprintf(stderr, "create_sdl_target failed\n");
        return 1;
    }
    std::vector<std::uint8_t> bmp = make_bmp(width, height);
    target->set_image_provider([&bmp](const std::string&) { return bmp; });

    const long base = rss_kb(false);
    int failures = 0;
    for (int i = 0; i < count; ++i) {
        const std::string url = "mem://page" + std::to_string(i);
        const render::DecodedImage* img = target->get_image(url);
        const bool ok = img && img->width == width && img->height == height &&
                        img->rgba.size() == static_cast<std::size_t>(width) * height * 4;
        if (!ok) ++failures;
        // 摸一下像素，确保解码真的发生了（不是空壳条目）
        if (ok) {
            volatile std::uint8_t probe = img->rgba[img->rgba.size() / 2];
            (void)probe;
        }
        std::printf("sample,%d,%ld,%ld,%d,%d,%d\n", i, rss_kb(false), rss_kb(true),
                    img ? img->width : 0, img ? img->height : 0, ok ? 1 : 0);
    }
    std::printf("summary,count=%d,failures=%d,rss_base_kb=%ld,rss_peak_kb=%ld,rss_end_kb=%ld\n",
                count, failures, base, rss_kb(true), rss_kb(false));

    // 缓存统计：target 还活着，缓存仍注册在预算里
    std::vector<mem::CacheSnapshot> rows;
    mem::MemoryBudget::instance().snapshot(rows);
    for (const mem::CacheSnapshot& r : rows) {
        std::printf("cache,%s,bytes=%zu,cap=%zu,floor=%zu,hits=%llu,miss=%llu,evict=%llu\n",
                    r.name ? r.name : "?", r.bytes, r.cap, r.floor,
                    (unsigned long long)r.hits, (unsigned long long)r.misses,
                    (unsigned long long)r.evicts);
    }
    mem::MemoryBudget::instance().dump("image-probe");
    return failures == 0 ? 0 : 1;
}
