// test_svg_text.cpp —— SVG 内 <text>/<tspan> 的字体面注册（P1 回归）。
//
// 背景：lunasvg 不会自己找系统字体。一个字体面都不注册时，<text> **静默渲染为空白**
//（不崩、不报错）。2026-12-19 实测：Arial / serif / 不写 font-family / 未知族名 /
// 中文 / 数学符号的 opaque 像素全部为 0；注册后 Hello=469、∑∫√∞=637。
//
// 本测试守三件事：
//   1) 两个线程并发首次使用 SvgCache（谁先到谁在 call_once 里注册字体面）
//      ——两边都必须画出文字，不能出现"先跑的那个线程没注册，另一个也空白"；
//   2) init_fonts() 之后独立实例也能画出文字（注册是进程级的）；
//   3) 找不到字体文件时以 77 退出（CTest SKIP），不伪装成通过。
//
// 字体目录：argv[1]，默认 <SR_TESTDATA_DIR>/fonts。

#include "../Render/SvgCache.h"
#include "../Platform/Platform.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

// 拉丁 + 无 font-family 之外的常见写法：Arial 是最常见的内联 SVG 族名。
static const char* kSvg =
    "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"240\" height=\"48\">"
    "<text x=\"6\" y=\"34\" font-size=\"26\" font-family=\"Arial\">Hello</text></svg>";

// 中文：只断言"不比空白更差"——机上没有 CJK 面时允许仍为 0，但不许崩。
// 30×44 一带缺口的页面轮廓（错误页几何标记同款）：只有一条 path + currentColor。
static const char* kSvgMarker =
    "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"36\" height=\"44\" viewBox=\"0 0 36 44\">"
    "<path d=\"M0.5 0.5 H23 M0.5 0.5 V43.5 M0.5 43.5 H35.5 M35.5 16 V43.5 M24 16 H35.5\" "
    "fill=\"none\" stroke=\"currentColor\" stroke-width=\"1\"/></svg>";

static const char* kSvgCjk =
    "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"240\" height=\"48\">"
    "<text x=\"6\" y=\"34\" font-size=\"26\">中文</text></svg>";

static int opaque_pixels(const render::SvgCache::Raster* raster)
{
    if (!raster || raster->width <= 0 || raster->height <= 0) return -1;
    int n = 0;
    for (std::size_t i = 0; i < raster->rgba.size(); i += 4)
        if (raster->rgba[i + 3] > 8) ++n;
    return n;
}

static std::string testdata_dir()
{
    if (const char* e = std::getenv("SR_TESTDATA_DIR"); e && *e) return e;
#ifdef SR_TESTDATA_DIR
    return SR_TESTDATA_DIR;
#else
    return "data";
#endif
}

int main(int argc, char** argv)
{
    std::string dir;
    if (argc > 1) dir = argv[1];
    else dir = testdata_dir() + "/fonts";

    // 让 SvgCache 内部走默认路径时也能找到字体（模拟真实部署 <exe>/fonts/）。
    plat::set_env("SIMPLEADER_FONT_DIR", dir.c_str());

    // 1) 并发首次使用：注册必须由 call_once 保证完成，再做任何渲染。
    {
        std::atomic<int> with_text{0};
        auto worker = [&with_text] {
            render::SvgCache cache;
            const std::uint64_t id = cache.load(kSvg);
            const int n = opaque_pixels(cache.render(id, 240, 48, ""));
            if (n > 0) ++with_text;
        };
        std::thread a(worker), b(worker);
        a.join();
        b.join();
        CHECK(with_text.load() == 2);
    }

    // 2) 显式 init：幂等，且报告已注册的面数。
    const std::size_t faces = render::init_fonts(dir);
    if (faces == 0)
    {
        std::printf("SKIP test_svg_text: %s 下没有可用字体文件\n", dir.c_str());
        return 77;
    }
    CHECK(render::fonts_ready());
    std::printf("registered font faces: %zu\n", faces);

    // 3) 独立实例复现（证明注册是进程级的，不依赖某个 SvgCache 对象）。
    {
        render::SvgCache cache;
        const std::uint64_t id = cache.load(kSvg);
        CHECK(opaque_pixels(cache.render(id, 240, 48, "")) > 0);
    }

    // 3b) currentColor 归一化回归（本缺陷的现场）：
    //     litehtml 的 web_color::to_string() 输出**不带 # 的十六进制**（"A33327FF"），
    //     直接塞进 stroke="…" 是非法颜色 → 图元不画、整张图空、尺寸却正常。
    //     断言：同一个 path，currentColor + litehtml 口径颜色 与 显式 #RRGGBB 等效。
    {
        render::SvgCache cache;
        const std::uint64_t id = cache.load(kSvgMarker);
        const int via_current = opaque_pixels(cache.render(id, 36, 44, "A33327FF"));
        const int via_explicit = opaque_pixels(cache.render(id, 36, 44, "#A33327"));
        std::printf("marker opaque: currentColor=%d explicit=%d\n", via_current, via_explicit);
        CHECK(via_current > 0);
        CHECK(via_explicit > 0);
        CHECK(via_current == via_explicit);
    }

    // 4) 中文：不崩、位图有效即可（CJK 面是否存在取决于机器）。
    {
        render::SvgCache cache;
        const std::uint64_t id = cache.load(kSvgCjk);
        const render::SvgCache::Raster* r = cache.render(id, 240, 48, "");
        CHECK(r != nullptr);
        if (r) std::printf("cjk opaque pixels: %d（0 表示本机没有 CJK 面）\n", opaque_pixels(r));
    }

    if (g_fail == 0) std::printf("test_svg_text: OK\n");
    return g_fail ? 1 : 0;
}
