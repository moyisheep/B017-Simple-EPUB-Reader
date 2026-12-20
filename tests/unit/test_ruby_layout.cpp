// test_ruby_layout.cpp —— <ruby> 注音的版式断言
//
// 两条口径混用：
//   * 几何（litehtml placement）看行盒与行距；
//   * 墨迹（渲染出的 PPM）看「注音到底画在哪」——注音是用 position:relative 抬起来的，
//     placement 报的是未偏移位置，位置类断言必须看像素。
// 断言：
//   1. 基字宽度不变：ruby 页里基字所在行带的墨迹列范围 == 纯文本页同字；
//   2. 注音整体画在基字上方，且横向落在基字范围内；
//   3. 行盒随注音增高；
//   4. 含注音的行不压到下一行；
//   5. 拉丁基字 + 假名注音不崩、行盒正常。
#include "../Book/RubyMarkup.h"
#include "HtmlProbe.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

int g_fail = 0;

void check(bool ok, const char* what)
{
    if (!ok) std::printf("[FAIL] %s\n", what);
    if (!ok) ++g_fail;
}

std::string rewritten(const std::string& html)
{
    std::string copy = html;
    bookcss::rewrite_ruby(copy);
    return copy;
}

const char* kCss =
    "body{margin:0;padding:10px;width:360px;font-family:\"Georgia\",serif;"
    "font-size:18px;line-height:1.2}p{margin:0}";

// ---- 墨迹分析 ----
struct Image {
    int w = 0;
    int h = 0;
    std::vector<unsigned char> rgb;
    bool ok = false;
};

Image load_ppm(const std::string& path)
{
    Image img;
    std::ifstream f(path, std::ios::binary);
    std::string magic;
    int maxv = 0;
    if (!(f >> magic >> img.w >> img.h >> maxv)) return img;
    if (magic != "P6" || img.w <= 0 || img.h <= 0 || maxv != 255) return img;
    f.get();
    img.rgb.resize(static_cast<std::size_t>(img.w) * img.h * 3);
    if (!f.read(reinterpret_cast<char*>(img.rgb.data()), static_cast<std::streamsize>(img.rgb.size())))
        return img;
    img.ok = true;
    return img;
}

bool is_ink(const Image& img, int x, int y)
{
    const std::size_t o = (static_cast<std::size_t>(y) * img.w + x) * 3;
    const int lum = (img.rgb[o] * 30 + img.rgb[o + 1] * 59 + img.rgb[o + 2] * 11) / 100;
    return lum < 160;
}

struct Box {
    int top = -1;
    int bottom = -1;
    int x_min = -1;
    int x_max = -1;
    bool valid() const { return top >= 0; }
};

Box ink_box(const Image& img, int y0, int y1)
{
    Box box;
    for (int y = y0 < 0 ? 0 : y0; y < y1 && y < img.h; ++y) {
        for (int x = 0; x < img.w; ++x) {
            if (!is_ink(img, x, y)) continue;
            if (box.top < 0) box.top = y;
            box.bottom = y;
            if (box.x_min < 0 || x < box.x_min) box.x_min = x;
            if (x > box.x_max) box.x_max = x;
        }
    }
    return box;
}

std::vector<int> ink_rows(const Image& img)
{
    std::vector<int> rows;
    for (int y = 0; y < img.h; ++y) {
        for (int x = 0; x < img.w; ++x) {
            if (is_ink(img, x, y)) {
                rows.push_back(y);
                break;
            }
        }
    }
    return rows;
}

bool render_page(const std::string& html, const std::string& out)
{
    if (!render::render_html_to_ppm(html, out, 400, 240)) return false;
    return fs::exists(out);
}

std::string page(const char* body)
{
    return std::string("<html><head><meta charset=\"utf-8\"><style>") + kCss +
           "</style></head><body>" + body + "</body></html>";
}

} // namespace

int main()
{
    const fs::path dir = "test-output/ruby-layout";
    std::error_code ec;
    fs::create_directories(dir, ec);

    // ---- 1/2. 基字不变 + 注音画在基字上方且横向不越界 ----
    {
        const fs::path plain_ppm = dir / "plain.ppm";
        const fs::path ruby_ppm = dir / "ruby.ppm";
        check(render_page(page("<p>\u9AEE</p>"), plain_ppm.string()), "参照页渲染");
        // 页里只放基字 + 注音：多一个后续字会落进基字行带，污染「基字列范围」的判定。
        check(render_page(rewritten(page("<p><ruby>\u9AEE<rt>f\u0101</rt></ruby></p>")),
                          ruby_ppm.string()),
              "ruby 页渲染");

        const Image a = load_ppm(plain_ppm.string());
        const Image b = load_ppm(ruby_ppm.string());
        check(a.ok && b.ok, "两张 PPM 可解析");
        if (a.ok && b.ok) {
            const Box base_ref = ink_box(a, 0, a.h);
            check(base_ref.valid(), "参照页有墨迹");
            const int glyph_h = (base_ref.bottom - base_ref.top) + 1;
            const std::vector<int> rows = ink_rows(b);
            check(base_ref.valid() && static_cast<int>(rows.size()) >= glyph_h,
                  "ruby 页墨迹行数不少于基字高度");
            if (base_ref.valid() && static_cast<int>(rows.size()) >= glyph_h) {
                // 注音在基字上方：最下面 glyph_h 行墨迹属于基字，其余属于注音。
                const int split =
                    rows[rows.size() - static_cast<std::size_t>(glyph_h)];
                const Box base = ink_box(b, split, b.h);
                const Box anno = ink_box(b, 0, split);
                check(base.valid() && anno.valid(), "基字行与注音行都有墨迹");
                if (base.valid() && anno.valid()) {
                    check(std::abs(base.x_min - base_ref.x_min) <= 1,
                          "基字墨迹左沿与纯文本一致（基字宽度/位置不变）");
                    check(std::abs(base.x_max - base_ref.x_max) <= 1,
                          "基字墨迹右沿与纯文本一致（基字没被缩）");
                    check(anno.bottom < base.top, "注音整体在基字之上（不与基字重叠）");
                    check(anno.x_min >= base_ref.x_min - 2 && anno.x_max <= base_ref.x_max + 2,
                          "注音墨迹横向落在基字范围内");
                    std::printf("  [info] 基字列 [%d,%d] 行 [%d,%d]；注音列 [%d,%d] 行 [%d,%d]\n",
                                base.x_min, base.x_max, base.top, base.bottom, anno.x_min,
                                anno.x_max, anno.top, anno.bottom);
                }
            }
        }
    }

    // ---- 3. 行盒增高 ----
    {
        probe::Page plain(400, 300);
        check(plain.layout(page("<p id=\"p\">\u9AEE</p>"), kCss), "行盒参照页排版");
        probe::Page ruby(400, 300);
        check(ruby.layout(
                  rewritten(page("<p id=\"p\"><ruby>\u9AEE<rt>f\u0101</rt></ruby>\u7ED8</p>")), kCss),
              "行盒 ruby 页排版");
        const probe::Rect p_plain = plain.rect("p");
        const probe::Rect p_ruby = ruby.rect("p");
        check(p_plain.h > 0.0f && p_ruby.h > p_plain.h + 3.0f, "含 ruby 的行盒比纯文本行高");
        std::printf("  [info] 行盒高：纯文本 %.1f → 含 ruby %.1f\n",
                    static_cast<double>(p_plain.h), static_cast<double>(p_ruby.h));
    }

    // ---- 4. 含注音的行不压到下一行（line-height 1.2 故意偏紧） ----
    {
        probe::Page page3(400, 300);
        check(page3.layout(rewritten(page("<p id=\"l1\">\u7B2C\u4E00\u884C</p>"
                                          "<p id=\"l2\"><ruby>\u9AEE<rt>f\u0101</rt></ruby>\u7ED8</p>"
                                          "<p id=\"l3\">\u7B2C\u4E09\u884C</p>")),
                           kCss),
              "三行页排版");
        const probe::Rect l1 = page3.rect("l1");
        const probe::Rect l2 = page3.rect("l2");
        const probe::Rect l3 = page3.rect("l3");
        check(l2.h > l1.h + 3.0f, "含 ruby 的行盒比上一行高（注音有地方放）");
        check(l3.y >= l2.bottom() - 0.5f, "含 ruby 的行不越界压到下一行");
        std::printf("  [info] 行盒：l1 %.1f / l2 %.1f / l3 %.1f\n", static_cast<double>(l1.h),
                    static_cast<double>(l2.h), static_cast<double>(l3.h));
    }

    // ---- 5. 反向混排：拉丁基字 + 假名注音 ----
    {
        probe::Page page5(400, 300);
        check(page5.layout(rewritten(page("<p id=\"p\"><ruby>A<rt>\u3048\u30FC</rt></ruby>"
                                          "<ruby>\u6F22<rt>kan</rt></ruby>\u6587</p>")),
                           kCss),
              "混排页排版不崩");
        const probe::Rect p = page5.rect("p");
        check(p.w > 0.0f && p.h > 0.0f, "混排页有内容");
        check(p.h < 60.0f, "混排页没有被注音撑成异常多行");
    }

    std::printf("test_ruby_layout: %s（失败 %d）\n", g_fail ? "FAILED" : "OK", g_fail);
    return g_fail ? 1 : 0;
}
