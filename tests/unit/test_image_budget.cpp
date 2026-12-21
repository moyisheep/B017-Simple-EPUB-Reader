// S5 图像解码预算回归（SIMP-18）：解码前的尺寸闸门 + 边界不被误伤。
//
// 判据纪律：
//   * 正向：48MP（8000×6000）**必须**允许——防护不能把正常照片一起拒掉；
//   * 反向：400MP（20000×20000）必须拒，且关掉预算开关（SR_IMAGE_BUDGET_OFF=1）
//     后同一份样本必须放行——证明拒绝是这条闸门挣来的，不是样本本身读不出头；
//   * 通道可用：能读头的正常样本一定通过（否则"拒绝"可能只是 `stbi_info` 根本没工作）；
//   * 本用例不落盘、不解码像素（只读头），因此没有工作区外产物。

#include "../Book/ImageBudget.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static const char* const NEWLINE = "\n";

static int g_fail = 0;
static int g_pass = 0;
#define CHECK(cond) do { if (cond) { ++g_pass; } else { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; } } while (0)

static void set_budget_off(bool off)
{
#if defined(_WIN32)
    _putenv_s("SR_IMAGE_BUDGET_OFF", off ? "1" : "0");
#else
    setenv("SR_IMAGE_BUDGET_OFF", off ? "1" : "0", 1);
#endif
}

// 只写 **PNM(P6) 头**：stb 的 `*_info` 读到 maxval 就把宽高交出来，不需要像素数据，
// 也不会像 PNG 那样在超大尺寸上被自家的一致性检查拦掉——正合适用来单测「尺寸闸」。
static std::vector<unsigned char> image_header(uint32_t w, uint32_t h)
{
    char buf[64] = {};
    std::snprintf(buf, sizeof(buf), "P6 %u %u 255 ", w, h);
    return std::vector<unsigned char>(buf, buf + std::strlen(buf));
}

int main()
{
    set_budget_off(false);

    // ---------- 1) 通道可用：正常小图必须通过 ----------
    {
        const auto small = image_header(64, 64);
        const bookutil::ImageHeader h = bookutil::probe_image_header(small.data(), small.size());
        std::printf("  [info] 64x64  ok=%d %dx%d pixels=%llu reason=%s\n", h.ok ? 1 : 0,
                    h.width, h.height, static_cast<unsigned long long>(h.pixels),
                    h.reason.c_str());
        CHECK(h.ok);
        CHECK(h.pixels == 64ull * 64ull);
    }

    // ---------- 2) 48MP（8000×6000）必须允许（防护不许误伤正常照片） ----------
    {
        const auto photo = image_header(8000, 6000);
        const bookutil::ImageHeader h = bookutil::probe_image_header(photo.data(), photo.size());
        std::printf("  [info] 8000x6000 ok=%d pixels=%llu reason=%s\n", h.ok ? 1 : 0,
                    static_cast<unsigned long long>(h.pixels), h.reason.c_str());
        CHECK(h.ok);
        CHECK(h.pixels == 48ull * 1000ull * 1000ull);
    }

    // ---------- 3) 400MP：必须拒（且理由是 too-large，不是读不出头） ----------
    {
        const auto huge = image_header(20000, 20000);
        const bookutil::ImageHeader h = bookutil::probe_image_header(huge.data(), huge.size());
        std::printf("  [info] stb-failure: %s\n",
                    stbi_failure_reason() ? stbi_failure_reason() : "(none)");
        std::printf("  [info] 20000x20000 ok=%d pixels=%llu reason=%s\n", h.ok ? 1 : 0,
                    static_cast<unsigned long long>(h.pixels), h.reason.c_str());
        CHECK(!h.ok);
        CHECK(h.reason == "too-large");
        CHECK(h.pixels == 400ull * 1000ull * 1000ull);   // 头部尺寸确实读到了

        // 反向自证：关掉预算开关，同一份样本必须放行
        set_budget_off(true);
        const bookutil::ImageHeader off = bookutil::probe_image_header(huge.data(), huge.size());
        set_budget_off(false);
        std::printf("  [info] 20000x20000 budget-off ok=%d\n", off.ok ? 1 : 0);
        CHECK(off.ok);
    }

    // ---------- 3b) 拒绝原因可观测：见过大图就记 TooLarge ----------
    {
        bookutil::reset_image_reject_for_test();
        const auto huge = image_header(20000, 20000);
        (void)bookutil::probe_image_header(huge.data(), huge.size());
        CHECK(bookutil::last_image_reject() == bookutil::ImageReject::TooLarge);
    }

    // ---------- 3c) 内存压力：落缓存的 bad_alloc 必须降级为「这张图不显示」 ----------
    // 1M×1M 像素 = 4 TB，resize 必然抛 bad_alloc；函数必须接住、清空、记原因，不许 terminate。
    {
        bookutil::reset_image_reject_for_test();
        std::vector<uint8_t> out;
        const unsigned char px[8] = { 0 };
        const bool ok = bookutil::copy_decoded_pixels(px, 1 << 20, 1 << 20, out);
        std::printf("  [info] oom: ok=%d out=%zu reject=%d%s", ok ? 1 : 0, out.size(),
                    static_cast<int>(bookutil::last_image_reject()), NEWLINE);
        CHECK(!ok);
        CHECK(out.empty());
        CHECK(bookutil::last_image_reject() == bookutil::ImageReject::OutOfMemory);

        // 阴性对照：正常尺寸必须真的拷进来（否则「拒绝」是恒真）
        bookutil::reset_image_reject_for_test();
        std::vector<uint8_t> okOut;
        unsigned char tiny[4 * 4 * 4] = { 0xAB };
        const bool okc = bookutil::copy_decoded_pixels(tiny, 4, 4, okOut);
        std::printf("  [info] 4x4 copy: ok=%d bytes=%zu%s", okc ? 1 : 0, okOut.size(), NEWLINE);
        CHECK(okc);
        CHECK(okOut.size() == 64);
        CHECK(okOut[0] == 0xAB);
        CHECK(bookutil::last_image_reject() == bookutil::ImageReject::None);
    }

    // ---------- 4) 非图像字节：报 unreadable-header（与尺寸闸区分开） ----------
    {
        const std::string junk = "this is not an image at all";
        const bookutil::ImageHeader h =
            bookutil::probe_image_header(junk.data(), junk.size());
        std::printf("  [info] junk ok=%d reason=%s\n", h.ok ? 1 : 0, h.reason.c_str());
        CHECK(!h.ok);
        CHECK(h.reason == "unreadable-header");
    }

    // ---------- 5) 空输入不许当成 0×0 的合法图 ----------
    {
        const bookutil::ImageHeader h = bookutil::probe_image_header(nullptr, 0);
        CHECK(!h.ok);
        CHECK(h.reason == "empty-or-oversized-input");
    }

    std::printf("image_budget: %d checks, %d failed\n", g_pass + g_fail, g_fail);
    if (g_fail == 0) std::printf("image_budget: OK\n");
    return g_fail == 0 ? 0 : 1;
}
