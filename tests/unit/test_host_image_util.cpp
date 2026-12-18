// ============================================================================
// test_host_image_util.cpp —— P2-1/P2-5/L8 host 侧 RGBA 转换助手回归。
// 覆盖：
//   1) rgba_to_rgb_into：RGBA8→RGB8 紧凑去交错（含空指针/零尺寸安全）；
//   2) rgba_to_wx_image：单遍 RGB+Alpha 直接写缓冲，alpha 逐像素透传；
//   3) paint_source_changed：P2-1 帧去重谓词（首帧/同步计数推进/尺寸变化）。
// 纯像素与纯函数断言，不创建 wxApp / 不依赖 GUI。
// ============================================================================
#include "../App/HostImageUtil.h"

#include <cstdint>
#include <cstdio>
#include <vector>

#include <wx/image.h>

namespace {
int g_fail = 0;
void check(bool cond, const char* msg) {
    if (!cond) { std::printf("[FAIL] %s\n", msg); ++g_fail; }
}
}  // namespace

// 链接 SDL 兼容层（sdl_compat）会带入 wxEntry 对应用入口工厂的引用；
// 本用例只测 host_image::* 纯函数，从不创建 wxApp，这里给一个空实现即可。
class wxApp;
wxApp* wxCreateApp() { return nullptr; }

int main() {
    const int w = 3, h = 2;
    const std::size_t n = static_cast<std::size_t>(w) * h;

    std::vector<std::uint8_t> rgba(n * 4);
    for (std::size_t i = 0; i < n; ++i) {
        rgba[i * 4 + 0] = static_cast<std::uint8_t>(i * 10 + 1);
        rgba[i * 4 + 1] = static_cast<std::uint8_t>(i * 10 + 2);
        rgba[i * 4 + 2] = static_cast<std::uint8_t>(i * 10 + 3);
        rgba[i * 4 + 3] = 255;
    }

    // 1) RGBA→RGB 去交错
    std::vector<unsigned char> rgb(n * 3);
    host_image::rgba_to_rgb_into(rgba.data(), w, h, rgb.data());
    for (std::size_t i = 0; i < n; ++i) {
        check(rgb[i * 3 + 0] == rgba[i * 4 + 0], "rgb R channel");
        check(rgb[i * 3 + 1] == rgba[i * 4 + 1], "rgb G channel");
        check(rgb[i * 3 + 2] == rgba[i * 4 + 2], "rgb B channel");
    }
    host_image::rgba_to_rgb_into(nullptr, w, h, rgb.data());   // 空源安全
    host_image::rgba_to_rgb_into(rgba.data(), 0, h, rgb.data());  // 零宽安全

    // 2) RGBA→wxImage 单遍 RGB+Alpha
    wxImage img = host_image::rgba_to_wx_image(rgba.data(), w, h);
    check(img.IsOk(), "wxImage constructed");
    check(img.GetWidth() == w && img.GetHeight() == h, "wxImage dimensions");
    check(img.HasAlpha(), "wxImage carries alpha");
    const unsigned char* d = img.GetData();
    const unsigned char* a = img.GetAlpha();
    check(d != nullptr && a != nullptr, "wxImage buffers present");
    if (d && a) {
        for (std::size_t i = 0; i < n; ++i) {
            check(d[i * 3 + 0] == rgba[i * 4 + 0], "image R");
            check(d[i * 3 + 1] == rgba[i * 4 + 1], "image G");
            check(d[i * 3 + 2] == rgba[i * 4 + 2], "image B");
            check(a[i] == rgba[i * 4 + 3], "image A");
        }
    }

    // 半透明 alpha 透传（单遍写 alpha，不再需要第二遍循环）
    rgba[0 * 4 + 3] = 128;
    wxImage img2 = host_image::rgba_to_wx_image(rgba.data(), w, h);
    check(img2.IsOk() && img2.GetAlpha() && img2.GetAlpha()[0] == 128,
          "semi-transparent alpha passthrough");

    // 3) P2-1 帧去重谓词
    check(host_image::paint_source_changed(false, 0, 0, 1, 100) == true,
          "first frame always converts");
    check(host_image::paint_source_changed(true, 5, 100, 5, 100) == false,
          "same sync count and size skips conversion");
    check(host_image::paint_source_changed(true, 5, 100, 6, 100) == true,
          "advanced sync count triggers conversion");
    check(host_image::paint_source_changed(true, 5, 100, 5, 120) == true,
          "changed buffer size triggers conversion");

    if (g_fail != 0) {
        std::printf("[FAIL] host_image_util: %d check(s) failed\n", g_fail);
        return 1;
    }
    std::printf("[PASS] host_image_util\n");
    return 0;
}
