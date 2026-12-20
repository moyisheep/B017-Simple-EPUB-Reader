// font_switch_probe.cpp —— 字体切换的读者视角证据（只读）。
//
// 取一本真实中文书的同一章，只改 font-family 渲染两次，输出 PNG 供人眼比对，
// 并打印「每行字数 / 行高 / 实测行距」——用于证明「衬线/无衬线设置真的生效」。
// 用法：font_switch_probe <book> [out_dir]
#include "../Book/BookFactory.h"
#include "../Render/HeadlessRenderer.h"
#include "../Render/RenderInterfaces.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

constexpr int kPageWidth = 420;      // 阅读器窄栏
constexpr int kPageHeight = 760;
constexpr int kPad = 16;
constexpr float kFontPx = 18.0f;
constexpr float kLineHeightCss = 1.7f;

struct Setting {
    const char* slug;     // 输出文件名 page_<slug>.ppm/.png
    const char* label;    // 表头显示
    const char* family;   // 与 App 拼法一致："<font_name>",serif
};

struct LineStats {
    int lines = 0;
    double pitch = 0.0;   // 实测行首间距中位数（px）
    int first_ink_y = -1;
};

// 逐行统计：某行暗像素数超阈值的一段算一行，行首间距取中位数。
LineStats analyze_ppm(const std::string& path)
{
    LineStats st;
    std::ifstream f(path, std::ios::binary);
    std::string magic;
    int w = 0, h = 0, maxv = 0;
    if (!(f >> magic >> w >> h >> maxv)) return st;
    if (magic != "P6" || w <= 0 || h <= 0 || maxv != 255) return st;
    f.get();
    std::vector<unsigned char> rgb(static_cast<std::size_t>(w) * h * 3);
    if (!f.read(reinterpret_cast<char*>(rgb.data()), static_cast<std::streamsize>(rgb.size())))
        return st;
    std::vector<int> tops;
    bool in_line = false;
    int gap = 0;
    for (int y = 0; y < h; ++y) {
        int ink = 0;
        for (int x = 0; x < w; ++x) {
            const std::size_t o = (static_cast<std::size_t>(y) * w + x) * 3;
            const int lum = (rgb[o] * 30 + rgb[o + 1] * 59 + rgb[o + 2] * 11) / 100;
            if (lum < 160) ++ink;
        }
        if (ink > 3) {
            if (!in_line) {
                tops.push_back(y);
                in_line = true;
                if (st.first_ink_y < 0) st.first_ink_y = y;
            }
            gap = 0;
        } else if (in_line && ++gap > 3) {
            in_line = false;
        }
    }
    st.lines = static_cast<int>(tops.size());
    std::vector<int> pitch;
    for (std::size_t i = 1; i < tops.size(); ++i) {
        const int d = tops[i] - tops[i - 1];
        if (d > 8) pitch.push_back(d);   // 掉过短间距（着重号/上下标）
    }
    if (!pitch.empty()) {
        std::sort(pitch.begin(), pitch.end());
        st.pitch = static_cast<double>(pitch[pitch.size() / 2]);
    }
    return st;
}

// 把阅读器正文样式注入章节 <head> 末尾（书的 <style> 在前，同特异性下后来者胜）。
std::string with_reader_css(const std::string& chapter, const char* family)
{
    const std::string fam(family);
    const std::string css =
        "<style>html,body{margin:0;padding:0;background:#fffdf8;color:#202020}"
        "body{font-family:" + fam + ";font-size:18px;line-height:1.7;"
        "text-align:justify;padding:16px}"
        "p{margin:0 0 .7em;text-indent:2em}"
        "h1,h2,h3{font-family:" + fam + ";text-align:center;"
        "font-size:1.2em;line-height:1.5;margin:0 0 .8em}</style>";
    const std::size_t at = chapter.rfind("</head>");
    if (at != std::string::npos) return chapter.substr(0, at) + css + chapter.substr(at);
    return css + chapter;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2) {
        std::printf("用法：font_switch_probe <book> [out_dir]\n");
        return 2;
    }
    const std::string book_path = argv[1];
    const fs::path out = (argc > 2) ? fs::path(argv[2]) : fs::path("test-output/font-switch");
    std::error_code ec;
    fs::create_directories(out, ec);

    auto book = BookFactory::create(book_path);
    if (!book || !book->load(book_path)) {
        std::printf("无法打开：%s\n", book_path.c_str());
        return 1;
    }
    // 取第一个正文足够长的章节（跳过封面/版权页）。
    std::string chapter;
    std::string chapter_href;
    for (const auto& item : book->get_spine()) {
        const std::string html = book->get_string(item.href);
        if (html.size() > 1200) {
            chapter = html;
            chapter_href = item.href;
            break;
        }
    }
    if (chapter.empty()) {
        std::printf("没有可渲染的章节\n");
        return 1;
    }
    const std::string title = book->get_title();
    std::printf("书：%s\n章节：%s（%d 字节）\n", title.c_str(), chapter_href.c_str(),
                static_cast<int>(chapter.size()));

    const Setting settings[] = {
        { "serif", "衬线 Georgia", "\"Georgia\",serif" },
        { "sans", "无衬线 Microsoft YaHei", "\"Microsoft YaHei\",serif" },
    };

    std::printf("\n%-26s %-8s %-8s %-8s %-6s\n", "设置", "行高px", "行距px", "每行字", "行数");
    int fail = 0;
    for (const Setting& st : settings) {
        const std::string html = with_reader_css(chapter, st.family);
        const fs::path ppm = out / (std::string("page_") + st.slug + ".ppm");
        const fs::path png = out / (std::string("page_") + st.slug + ".png");
        if (!render::render_html_to_ppm(html, ppm.string(), kPageWidth, kPageHeight) ||
            !render::render_html_to_png(html, png.string(), kPageWidth, kPageHeight)) {
            std::printf("[FAIL] 渲染 %s\n", st.label);
            ++fail;
            continue;
        }

        // 口径：与版式同源的 metrics（行高、汉字 advance）。
        auto metrics = render::create_metrics();
        litehtml::font_description d;
        d.family = st.family;
        d.size = litehtml::pixel_t(kFontPx);
        d.weight = 400;
        d.style = litehtml::font_style_normal;
        litehtml::font_metrics fm{};
        const litehtml::uint_ptr h = metrics->create_font(d, &fm);
        const float han = metrics->text_width(u8"\u4E2D", h);
        const int content_w = kPageWidth - kPad * 2;
        const int per_line = han > 0.0f ? static_cast<int>(content_w / han) : 0;
        const float line_height = fm.height;
        metrics->delete_font(h);

        const LineStats ls = analyze_ppm(ppm.string());
        std::printf("%-26s %-8.1f %-8.0f %-8d %-6d\n", st.label,
                    static_cast<double>(line_height), ls.pitch, per_line, ls.lines);
        std::printf("  → %s（首行墨迹 y=%d；CSS 行高 1.7×18=%.1fpx）\n", png.string().c_str(),
                    ls.first_ink_y, static_cast<double>(kLineHeightCss) * kFontPx);
    }
    std::printf("\nfont_switch_probe: %s\n", fail ? "FAILED" : "OK");
    return fail ? 1 : 0;
}
