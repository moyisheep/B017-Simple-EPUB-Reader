// css_probe.cpp —— CSS 生效性探针（命令行，SIMP-12「静默失效」排查用）
//
// 用途：把一个 HTML 文件排版成几何 + 图像，用来回答「这条 CSS 到底生效了没有」。
//   * 几何：按 id 打印 litehtml 计算出的 placement（x/y/w/h），可直接和预期值对；
//   * 图像：调 render::render_html_to_ppm 出 PPM，用于「预期 vs 实际」对照图。
//
// 为什么单独一个工具而不是往测试里塞：判读过程中要反复改 HTML 试不同写法，
// 命令行比重新编译测试快；测试套件只固化最终结论。
//
// 用法：
//   css_probe <input.html> [--out out.ppm] [--width 800] [--height 600]
//             [--ids id1,id2,...]
//   css_probe --text "<html…>"  [同上]      直接给 HTML 字符串（省一次落盘）
//   --compat                              先过 bookcss::normalize_inline_styles（书源 CSS 归一化）
//
// 输出（每行一条，便于脚本 grep）：
//   GEOM <id> x=<x> y=<y> w=<w> h=<h>
//   DOC  height=<排版总高> width=<视口宽>
//   PPM  <路径>
//
// 无 id 时只输出 DOC 与 PPM。

#include "../Platform/OutputDir.h"
#include "../unit/HtmlProbe.h"

#include "../Render/HeadlessRenderer.h"

#include "CssCompat.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

std::string read_text_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return {};
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

std::vector<std::string> split_commas(const std::string& in) {
    std::vector<std::string> out;
    size_t start = 0;
    while (start <= in.size()) {
        const size_t comma = in.find(',', start);
        const std::string one =
            in.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        if (!one.empty()) out.push_back(one);
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    return out;
}

} // namespace

int main(int argc, char** argv) {
    std::string html;
    std::string out_ppm = (plat::output_dir("probe") / "css_probe.ppm").string();
    std::vector<std::string> ids;
    int width = 800;
    int height = 600;
    bool compat = false;

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--text" && i + 1 < argc) {
            html = argv[++i];
        } else if (a == "--out" && i + 1 < argc) {
            out_ppm = argv[++i];
        } else if (a == "--width" && i + 1 < argc) {
            width = std::atoi(argv[++i]);
        } else if (a == "--compat") {
            compat = true;
        } else if (a == "--height" && i + 1 < argc) {
            height = std::atoi(argv[++i]);
        } else if (a == "--ids" && i + 1 < argc) {
            ids = split_commas(argv[++i]);
        } else if (!a.empty() && a[0] != '-' && html.empty()) {
            html = read_text_file(a);
            if (html.empty()) {
                std::fprintf(stderr, "css_probe: 读不到输入文件 %s\n", a.c_str());
                return 2;
            }
        }
    }
    if (html.empty()) {
        std::fprintf(stderr, "用法: css_probe <input.html> [--out out.ppm] [--width 800] "
                             "[--height 600] [--ids a,b] [--compat]\n");
        return 2;
    }

    if (compat) {
        bookcss::normalize_inline_styles(html);
        std::printf("COMPAT on (bookcss::normalize_inline_styles)\n");
    }

    probe::Page page(width, height);
    if (!page.layout(html)) {
        std::fprintf(stderr, "css_probe: 排版失败（document::createFromString 返回空）\n");
        return 3;
    }
    std::printf("DOC  width=%d height=%.1f\n", width, page.content_height());

    for (const std::string& id : ids) {
        if (!page.by_id(id)) {
            std::printf("GEOM %s MISSING\n", id.c_str());
            continue;
        }
        const probe::Rect r = page.rect(id);
        std::printf("GEOM %s x=%.1f y=%.1f w=%.1f h=%.1f\n", id.c_str(), r.x, r.y, r.w, r.h);
    }

    if (!render::render_html_to_ppm(html, out_ppm, width, height)) {
        std::fprintf(stderr, "css_probe: 出图失败 %s\n", out_ppm.c_str());
        return 4;
    }
    std::printf("PPM  %s\n", out_ppm.c_str());
    return 0;
}
