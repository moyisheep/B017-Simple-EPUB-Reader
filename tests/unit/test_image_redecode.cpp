// test_image_redecode.cpp —— 「淘汰后重取必须重新解码出同一份位图」（SIMP-26）
//
// 为什么需要这条用例：图片类缓存在 CachePolicy 里设了 `keep_last = false`，即单条大于
// cap 时**连最后一条也淘汰**。这个决定的正当性完全建立在一个前提上：
// **调用方持 shared_ptr，缓存丢掉引用不会让它拿到空页，下次重取只是重解一次。**
// 本用例把"只是重解一次"从推断变成断言：
//
//   1. 真跑生产路径 `render::create_sdl_target()->get_image(url)`（stb 真解码）；
//   2. 记住第一次解码出的位图（尺寸 + RGBA 全字节）；
//   3. 塞进足够多的别的图，把第一条挤出去（并核对缓存占用确实没超 cap、evict > 0）；
//   4. 再次 `get_image(同一个 url)`：
//      * 必须拿到图，且**逐字节等于**第一次那份（memcmp == 0）；
//      * 且内容**非平凡**（存在多种字节值），不同 url 的位图**互不相同**——
//        否则"两次都解出同一张全白图"也会让 memcmp 通过。
//
// 额度由 SR_MEM_BUDGET_MB 给（默认 4MB）：sdl-image cap = 0.18 × 额度。
#include "CachePolicy.h"
#include "MemoryBudget.h"
#include "RenderInterfaces.h"
#include "SdlBackend.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
int g_checks = 0;

void check_true(const char* what, bool cond, long long actual, long long boundary) {
    ++g_checks;
    if (cond) return;
    ++g_failures;
    std::fprintf(stderr, "FAIL %s: got %lld, boundary %lld\n", what, actual, boundary);
}

// 内存里现生成 w×h 的 24 位 BMP；`seed` 让每个 URL 的像素互不相同，
// 这样"两次解码结果相同"才是有意义的断言（否则全白图也能 memcmp 相等）。
std::vector<std::uint8_t> make_bmp(int w, int h, int seed) {
    const int row_bytes = (w * 3 + 3) & ~3;
    const std::size_t pixel_bytes = static_cast<std::size_t>(row_bytes) * static_cast<std::size_t>(h);
    std::vector<std::uint8_t> out(54 + pixel_bytes, 0);
    out[0] = 'B';
    out[1] = 'M';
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
    for (int y = 0; y < h; ++y) {
        std::uint8_t* row = out.data() + 54 + static_cast<std::size_t>(y) * row_bytes;
        for (int x = 0; x < w; ++x) {
            row[x * 3 + 0] = static_cast<std::uint8_t>((x + y + seed * 37) & 0xFF);
            row[x * 3 + 1] = static_cast<std::uint8_t>((x * 2 + seed * 11) & 0xFF);
            row[x * 3 + 2] = static_cast<std::uint8_t>((y * 3 + seed * 5) & 0xFF);
        }
    }
    return out;
}

struct Grab {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba;
};

Grab grab(const render::DecodedImage* img) {
    Grab g;
    if (!img) return g;
    g.width = img->width;
    g.height = img->height;
    g.rgba = img->rgba;
    return g;
}

std::size_t distinct_bytes(const std::vector<std::uint8_t>& v) {
    bool seen[256] = { false };
    std::size_t n = 0;
    for (std::uint8_t b : v) {
        if (!seen[b]) {
            seen[b] = true;
            ++n;
        }
    }
    return n;
}

}  // namespace

int main() {
    mem::MemoryBudget& budget = mem::MemoryBudget::instance();
    check_true("budget.enabled (SR_MEM_BUDGET_MB set)", budget.enabled(), 0, 1);

    constexpr int kW = 300;   // 300×300 RGBA = 360KB
    constexpr int kH = 300;
    std::vector<std::vector<std::uint8_t>> bmps;
    bmps.reserve(8);
    for (int i = 0; i < 8; ++i) bmps.push_back(make_bmp(kW, kH, i + 1));

    auto target = render::create_sdl_target(400, 300);
    if (!target) {
        std::fprintf(stderr, "FAIL create_sdl_target\n");
        return 1;
    }
    target->set_image_provider([&bmps](const std::string& url) -> std::vector<std::uint8_t> {
        const int index = url.empty() ? 0 : (url.back() - '0');
        if (index < 0 || index >= static_cast<int>(bmps.size())) return {};
        return bmps[static_cast<std::size_t>(index)];
    });

    // sdl-image 的 cap：额度 4MB 时 0.18 × 4MB = 737KB，只装得下两张 360KB 的图。
    const std::size_t cap = static_cast<std::size_t>(
        double(budget.limit()) * mem::policy::kSdlImage.cap_share);
    // 前提：cap 至少装得下一张（否则本用例等于在测"永远 miss"），且装不下 8 张
    // （否则挤不掉第一张，后面的"重解"就测不到）。
    const std::size_t one = static_cast<std::size_t>(kW) * kH * 4;
    check_true("cap holds at least one image", cap >= one,
               static_cast<long long>(cap), static_cast<long long>(one));
    check_true("cap holds fewer than 8 images", cap < 8 * one,
               static_cast<long long>(cap), static_cast<long long>(8 * one));

    const Grab first = grab(target->get_image("mem://img0"));
    check_true("first decode non-empty", !first.rgba.empty(),
               static_cast<long long>(first.rgba.size()), 1);
    check_true("first decode has expected size",
               first.rgba.size() == static_cast<std::size_t>(kW) * kH * 4,
               static_cast<long long>(first.rgba.size()), kW * kH * 4);
    // 非平凡：解码结果必须真有多种字节值（防"全白图 memcmp 相等"的假绿）
    const std::size_t first_distinct = distinct_bytes(first.rgba);
    check_true("first decode is non-trivial (>= 16 distinct byte values)",
               first_distinct >= 16, static_cast<long long>(first_distinct), 16);

    // 另一张图的位图必须与第一张不同——证明"相等"这件事本身有区分力
    const Grab second = grab(target->get_image("mem://img1"));
    check_true("second image differs from first",
               second.rgba.size() == first.rgba.size() &&
                   std::memcmp(second.rgba.data(), first.rgba.data(), first.rgba.size()) != 0,
               0, 1);

    // 把第一条挤出去：再取 6 张不同的图（cap 只装两张）
    for (int i = 2; i < 8; ++i) (void)target->get_image("mem://img" + std::to_string(i));

    std::vector<mem::CacheSnapshot> rows;
    budget.snapshot(rows);
    std::uint64_t evicts = 0;
    std::size_t sdl_bytes = 0;
    std::size_t sdl_cap = 0;
    for (const mem::CacheSnapshot& r : rows) {
        if (r.name && std::strcmp(r.name, "sdl-image") == 0) {
            evicts = r.evicts;
            sdl_bytes = r.bytes;
            sdl_cap = r.cap;
        }
    }
    check_true("evicted at least one image", evicts > 0, static_cast<long long>(evicts), 1);
    check_true("cache stayed within its cap", sdl_bytes <= sdl_cap,
               static_cast<long long>(sdl_bytes), static_cast<long long>(sdl_cap));

    // 重新请求第一张：必须重新解码，且与第一次逐字节相同。
    const Grab again = grab(target->get_image("mem://img0"));
    check_true("re-decode returns an image", !again.rgba.empty(),
               static_cast<long long>(again.rgba.size()), 1);
    check_true("re-decode same size",
               again.rgba.size() == first.rgba.size(),
               static_cast<long long>(again.rgba.size()),
               static_cast<long long>(first.rgba.size()));
    check_true("re-decode byte-identical to first decode",
               again.rgba.size() == first.rgba.size() &&
                   !first.rgba.empty() &&
                   std::memcmp(again.rgba.data(), first.rgba.data(), first.rgba.size()) == 0,
               0, 1);

    std::fprintf(stderr,
                 "[image_redecode] limit=%.1fMB sdl_cap=%.0fKB sdl_bytes=%.0fKB evict=%llu "
                 "first_bytes=%zu distinct=%zu checks=%d failures=%d\n",
                 double(budget.limit()) / (1024.0 * 1024.0), double(sdl_cap) / 1024.0,
                 double(sdl_bytes) / 1024.0, static_cast<unsigned long long>(evicts),
                 first.rgba.size(), first_distinct, g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
