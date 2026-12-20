// test_svg_cache.cpp —— 原生内联 SVG 缓存：解析/固有尺寸/aspect-fit/currentColor/通道序。
#include "../Render/SvgCache.h"
#include "../Engine/MathLayout.h"
#include "../Engine/SvgSource.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

static int g_fail = 0;
static int g_checks = 0;

static void check(bool ok, const char* what)
{
    ++g_checks;
    if (!ok)
    {
        ++g_fail;
        std::printf("FAIL: %s\n", what);
    }
}

static bool near(int a, int b, int eps = 2) { return a - b <= eps && b - a <= eps; }

int main()
{
    using render::SvgCache;

    // 1) 非法输入
    {
        SvgCache c;
        check(c.load("") == 0, "empty source rejected");
        check(c.load("<svg xmlns=\"http://www.w3.org/2000/svg\"><rect") == 0,
              "malformed svg rejected");
        int w = -1, h = -1;
        check(!c.size(999, w, h), "unknown id has no size");
    }

    // 2) 固有尺寸 + aspect-fit + 纯色通道序
    {
        SvgCache c;
        const std::uint64_t id = c.load(
            "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"100\" height=\"50\">"
            "<rect width=\"100\" height=\"50\" fill=\"#ff0000\"/></svg>");
        check(id != 0, "valid svg parsed");
        int w = 0, h = 0;
        check(c.size(id, w, h) && w == 100 && h == 50, "intrinsic size 100x50");

        const SvgCache::Raster* r = c.render(id, 200, 200, "#000000");
        check(r && r->width == 200 && r->height == 100, "aspect-fit 200x200 -> 200x100");
        check(r && r->rgba.size() == 200u * 100u * 4u, "rgba buffer size");
        if (r)
        {
            const auto px = [&](int x, int y) { return &r->rgba[(static_cast<std::size_t>(y) * r->width + x) * 4u]; };
            const std::uint8_t* p = px(100, 50);
            check(p[3] == 255, "opaque center alpha 255");
            check(near(p[0], 255) && near(p[1], 0) && near(p[2], 0), "red stays red (RGBA order)");
        }

        const SvgCache::Raster* r2 = c.render(id, 50, 50, "#000000");
        check(r2 && r2->width == 50 && r2->height == 25, "aspect-fit 50x50 -> 50x25");

        // 同参二次取用命中缓存（指针稳定）
        const SvgCache::Raster* r3 = c.render(id, 50, 50, "#000000");
        check(r3 == r2, "same key hits cache");
        check(c.bytes() > 0, "byte accounting on");
    }

    // 3) currentColor 替换
    {
        SvgCache c;
        const std::uint64_t id = c.load(
            "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"10\" height=\"10\">"
            "<rect width=\"10\" height=\"10\" fill=\"currentColor\"/></svg>");
        const SvgCache::Raster* blue = c.render(id, 10, 10, "#0000ff");
        const SvgCache::Raster* green = c.render(id, 10, 10, "#00ff00");
        check(blue && green, "currentColor variants rendered");
        if (blue && green)
        {
            check(near(blue->rgba[0], 0) && near(blue->rgba[2], 255), "currentColor -> blue");
            check(near(green->rgba[1], 255) && near(green->rgba[2], 0), "currentColor -> green");
            check(blue != green, "color is part of cache key");
        }
    }

    // 3b) 半透明反预乘：50% 红仍应是 R=255/alpha≈128（不能发暗/偏蓝）
    {
        SvgCache c;
        const std::uint64_t id = c.load(
            "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"4\" height=\"4\">"
            "<rect width=\"4\" height=\"4\" fill=\"#ff0000\" fill-opacity=\"0.5\"/></svg>");
        const SvgCache::Raster* r = c.render(id, 4, 4, "#000000");
        check(r != nullptr, "semi-transparent svg rendered");
        if (r)
        {
            const std::uint8_t* p = &r->rgba[(2 * 4 + 2) * 4];
            check(near(p[0], 255, 4), "unpremultiply keeps red channel bright");
            check(p[3] >= 110 && p[3] <= 145, "unpremultiply alpha ~50%");
        }
    }

    // 4) 无 width/height 时由 viewBox 推导（保持 2:1 比例）
    {
        SvgCache c;
        const std::uint64_t id = c.load(
            "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 4 2\">"
            "<rect width=\"4\" height=\"2\"/></svg>");
        int w = 0, h = 0;
        check(c.size(id, w, h) && w > 0 && h > 0 && near(w, h * 2, 1),
              "viewBox-only svg keeps its aspect ratio");
    }

    // 5) clear 释放
    {
        SvgCache c;
        const std::uint64_t id = c.load(
            "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"4\" height=\"4\">"
            "<rect width=\"4\" height=\"4\"/></svg>");
        (void)c.render(id, 4, 4, "#000000");
        c.clear();
        int w = 0, h = 0;
        check(!c.size(id, w, h), "clear drops documents");
        check(c.bytes() == 0, "clear drops rasters");
    }

    // 6) 命名空间前缀（Kobo/Adept 封面写法）：`<svg:svg>` / `<svg:image>`。
    //    lunasvg 不认前缀，SvgCache::load 入口必须归一后照常解析出固有尺寸；
    //    不归一的表现是「盒有尺寸、墨迹为零」（load 返回 0）。
    {
        SvgCache c;
        const std::uint64_t id = c.load(
            "<svg:svg viewBox=\"0 0 120 80\"><svg:image width=\"120\" height=\"80\"/></svg:svg>");
        check(id != 0, "prefixed <svg:svg> parses");
        int w = 0, h = 0;
        check(c.size(id, w, h) && w == 120 && h == 80,
              "prefixed <svg:svg> keeps viewBox intrinsic size 120x80");

        // 反例①：既无 viewBox 又无 width/height —— 不许崩，按 300x150 兜底
        const std::uint64_t plain_id = c.load("<svg:svg><svg:image/></svg:svg>");
        check(plain_id != 0, "prefixed svg without any size still parses");
        int w2 = 0, h2 = 0;
        check(c.size(plain_id, w2, h2) && w2 == 300 && h2 == 150,
              "no-size prefixed svg falls back to 300x150");

        // 归一化只动标签名：属性值与文本里的 "svg:" 必须原样保留
        const std::string markup =
            "<svg:svg data-x=\"svg:keep\"><text>a svg:b</text></svg:svg>";
        check(svgsrc::normalize_namespace(markup) ==
                  "<svg data-x=\"svg:keep\"><text>a svg:b</text></svg>",
              "normalize strips tag prefix only, keeps attribute values and text");
        const std::string plain_markup = "<svg viewBox=\"0 0 4 4\"><rect width=\"4\" height=\"4\"/></svg>";
        check(svgsrc::normalize_namespace(plain_markup) == plain_markup,
              "normalize leaves unprefixed markup untouched");
    }

    // 7) 前缀 SVG 块内的 <svg:image xlink:href=相对路径> 必须被内联成 data URI，
    //    否则 lunasvg 无 base-URI 可解析（封面空白）。块尾长度也不许按 `</svg>` 硬算。
    {
        const std::string html =
            "<body><svg:svg viewBox=\"0 0 10 10\">"
            "<svg:image width=\"10\" height=\"10\" xlink:href=\"pic.jpg\"/></svg:svg></body>";
        int calls = 0;
        const std::string out = srmath::inline_svg_external_images(
            html, [&](const std::string& href, std::vector<std::uint8_t>& bytes) {
                ++calls;
                if (href != "pic.jpg") return false;
                bytes = {0xFF, 0xD8, 0xFF, 0xE0};
                return true;
            });
        check(calls == 1, "prefixed block: resolver asked exactly once");
        check(out.find("data:image/jpeg;base64,") != std::string::npos,
              "prefixed block: <svg:image> href inlined as data uri");
        check(out.find("</svg:svg></body>") != std::string::npos,
              "prefixed block: closing tag kept whole (not truncated at </svg)");
    }

    std::printf("svg_cache: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
