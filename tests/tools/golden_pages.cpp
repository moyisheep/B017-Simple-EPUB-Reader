// golden_pages —— 给版式不变式 golden 出样本页的探针（SIMP-27）
//
// 为什么要单独一个探针：金样本的「反证」必须真的换一次渲染参数（字号 +1px、整页挪 1 DIP），
// 在既有 PNG 上做像素搬运是假的。这里用与屏幕/离屏导出同一条路径（Skia 无头渲染）出三页，
// 参数由命令行给，所以「同一页重渲」与「改一个字号的渲染」是同一条代码路径的两次调用。
//
// 用法：
//   golden_pages <输出目录> [--font-px N] [--offset-px N] [--only text|image|toc]
// 产物：<输出目录>/<sample>.ppm（P6），并打印每页尺寸。
// 三页覆盖：text = 纯文本正文；image = 正文 + 内嵌图片；toc = 目录（多级列表 + 序号）。
#include "../support/golden_diff.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <Render/HeadlessRenderer.h>

namespace {

struct PageSpec {
    const char* name;
    const char* html;
};

std::string text_page(int font_px) {
    std::string html = "<html><body style='background:#ffffff;color:#101010;padding:16px;"
                       "font-family:sans-serif;font-size:" + std::to_string(font_px) + "px;'>"
                       "<h2>第三章 排版与度量</h2>"
                       "<p>正文段落的行盒高度、首行缩进与行末位置是版式不变式的三个锚点。</p>"
                       "<p>第二段用来看断行：中文按字断行，避头尾规则会把标点从行首挤到上一行末尾。</p>"
                       "<p>第三段带标点挤压的场景：连续的全角标点（，。！？）在中文排版里会被压掉半个字宽。</p>"
                       "<p>第四段用来验证行高：行间距由 line-height 决定，与字号一起变动。</p>"
                       "<p>第五段是收尾，保证页面有足够多的墨迹行可供包围盒测量。</p>"
                       "</body></html>";
    return html;
}

std::string image_page(int font_px) {
    // 1x1 透明 PNG 会被图片解码器忽略，这里用内联 SVG 生成一块确定性的墨迹块，
    // 避免样本页依赖外部素材文件（金样本必须自洽）。
    std::string svg = "<svg xmlns='http://www.w3.org/2000/svg' width='160' height='80'>"
                      "<rect x='0' y='0' width='160' height='80' fill='#c8d8e8'/>"
                      "<circle cx='40' cy='40' r='28' fill='#3060a0'/>"
                      "<rect x='90' y='16' width='52' height='48' fill='#a04020'/></svg>";
    std::string html = "<html><body style='background:#ffffff;color:#101010;padding:16px;"
                       "font-family:sans-serif;font-size:" + std::to_string(font_px) + "px;'>"
                       "<h2>带图的一页</h2>"
                       "<p>图片与文字混排时，行盒高度会跟着图片高度变化。</p>"
                       "<p><img src='data:image/svg+xml;utf8," + svg + "'></p>"
                       "<p>图片之后的正文用来确认图片没有把后续行挤出版心。</p>"
                       "<p>最后一段用于补齐行数。</p>"
                       "</body></html>";
    return html;
}

std::string toc_page(int font_px) {
    std::string items;
    for (int i = 1; i <= 12; ++i) {
        const int level = (i % 4 == 0) ? 2 : 1;
        items += "<p style='margin:2px 0 2px " + std::to_string(level * 16) + "px'>";
        items += std::to_string(i) + (level == 2 ? ". 小节标题示例" : ". 章标题示例");
        items += "</p>";
    }
    std::string html = "<html><body style='background:#ffffff;color:#101010;padding:16px;"
                       "font-family:sans-serif;font-size:" + std::to_string(font_px) + "px;'>"
                       "<h2>目录</h2>" + items + "</body></html>";
    return html;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr,
                     "用法: golden_pages <输出目录> [--font-px N] [--offset-px N] "
                     "[--only text|image|toc]\n");
        return 3;
    }
    const std::string out_dir = argv[1];
    int font_px = 16;
    int offset_px = 0;
    std::string only;
    for (int i = 2; i < argc; ++i) {
        if (std::strcmp(argv[i], "--font-px") == 0 && i + 1 < argc) font_px = std::atoi(argv[++i]);
        else if (std::strcmp(argv[i], "--offset-px") == 0 && i + 1 < argc) offset_px = std::atoi(argv[++i]);
        else if (std::strcmp(argv[i], "--only") == 0 && i + 1 < argc) only = argv[++i];
        else {
            std::fprintf(stderr, "未知参数: %s\n", argv[i]);
            return 3;
        }
    }

    const int width = 720;
    const int height = 480;

    struct Case {
        const char* name;
        std::string html;
    };
    std::vector<Case> cases;
    cases.push_back({"text", text_page(font_px)});
    cases.push_back({"image", image_page(font_px)});
    cases.push_back({"toc", toc_page(font_px)});

    int rendered = 0;
    for (const Case& item : cases) {
        if (!only.empty() && only != item.name) continue;
        std::string html = item.html;
        if (offset_px != 0) {
            // 整页横移 = 版心左边界挪 offset 像素（改 padding-left，litehtml 一定认得，
            // 不依赖 position 支持）。这是真的重排，不是把旧图搬一搬。
            const std::string from = "padding:16px;";
            const std::string to = "padding:16px 16px 16px " + std::to_string(16 + offset_px) + "px;";
            const std::size_t at = html.find(from);
            if (at == std::string::npos) {
                std::fprintf(stderr, "样本页没有预期的 padding 锚点，无法注入位移\n");
                return 3;
            }
            html.replace(at, from.size(), to);
        }
        const std::string path = out_dir + "/" + item.name + ".ppm";
        if (!render::render_html_to_ppm(html, path, width, height, nullptr,
                                       render::HeadlessBackend::Skia)) {
            std::fprintf(stderr, "渲染失败: %s\n", item.name);
            return 1;
        }
        golden::Image check;
        if (!golden::load_ppm(path, check)) {
            std::fprintf(stderr, "回读失败: %s\n", path.c_str());
            return 1;
        }
        // 非平凡内容闸：整页纯白的样本页「比过了」什么也没证明。
        long ink = 0;
        for (std::size_t i = 0; i < check.rgb.size(); i += 3)
            if (check.rgb[i] < 200) ++ink;
        if (ink < 500) {
            std::fprintf(stderr, "样本页墨迹过少（%ld 像素），拒绝当作基线: %s\n", ink, item.name);
            return 1;
        }
        std::printf("[page] %-6s %dx%d font_px=%d offset_px=%d ink=%ld → %s\n", item.name,
                    check.width, check.height, font_px, offset_px, ink, path.c_str());
        ++rendered;
    }
    if (rendered == 0) {
        std::fprintf(stderr, "没有渲染任何样本页（--only 过滤掉了全部）\n");
        return 1;
    }
    return 0;
}
