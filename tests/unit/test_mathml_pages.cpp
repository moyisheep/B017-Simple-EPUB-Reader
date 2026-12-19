// test_mathml_pages.cpp —— 用户提供的 MathML 测试页逐公式回归 + 行为断言。
//
// 覆盖：
//   1) pages/ 下四份页面（Mozilla / Browser presentation / W3C 规范裁剪 / mml: 前缀）逐块排版，
//      断言不崩、位图非空、尺寸合理；presentation 页要求 unsupported == 0；
//   2) 行为断言：display=block 的 limits 与大型运算符放大、行内 limits 走右肩脚标、
//      ms 引号、menclose 边框、bevelled 分式、mstyle mathcolor、semantics 注解降级、
//      MathJax <script type="math/tex"> 改写为可见源码。
#include "../Engine/MathLayout.h"
#include "../Engine/MathRaster.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

namespace {

std::string read_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return {};
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// 抽取页面里所有 <math>…</math> / <mml:math>…</mml:math> 的**内部**片段。
std::vector<std::string> extract_blocks(const std::string& html) {
    const std::string low = lower(html);
    constexpr size_t kPlain = 5;   // "<math"
    constexpr size_t kPref = 9;    // "<mml:math"
    std::vector<std::string> out;
    size_t i = 0;
    while (i < low.size()) {
        const size_t p1 = low.find("<math", i);
        const size_t p2 = low.find("<mml:math", i);
        const size_t open = std::min(p1, p2);
        if (open == std::string::npos) break;
        const bool prefixed = (p2 != std::string::npos && (p1 == std::string::npos || p2 <= p1));
        const size_t after = open + (prefixed ? kPref : kPlain);
        if (after >= low.size() ||
            !(std::isspace(static_cast<unsigned char>(low[after])) || low[after] == '>' ||
              low[after] == '/')) {
            i = after;
            continue;
        }
        const size_t gt = html.find('>', after);
        if (gt == std::string::npos) break;
        bool selfClosing = false;
        for (size_t k = gt; k > open; --k) {
            const char c = html[k - 1];
            if (c == '/') { selfClosing = true; break; }
            if (!std::isspace(static_cast<unsigned char>(c))) break;
        }
        if (selfClosing) { i = gt + 1; continue; }
        const std::string closeTag = prefixed ? "</mml:math>" : "</math>";
        const size_t close = low.find(closeTag, gt);
        if (close == std::string::npos) break;
        out.push_back(html.substr(gt + 1, close - gt - 1));
        i = close + closeTag.size();
    }
    return out;
}

int count_text_ops(const srmath::MathLayout& l, const std::string& needle) {
    int n = 0;
    for (const auto& op : l.ops)
        if (op.kind == srmath::OpKind::Text && op.text == needle) ++n;
    return n;
}

struct PageStats {
    int blocks = 0, unsupported = 0, notOk = 0, rasterFail = 0, rasterTried = 0;
};

PageStats run_page(const std::string& path, int maxRaster) {
    PageStats st;
    const std::string html = read_file(path);
    if (html.empty()) {
        std::printf("[SKIP] 缺素材: %s\n", path.c_str());
        return st;
    }
    const std::vector<std::string> blocks = extract_blocks(html);
    st.blocks = static_cast<int>(blocks.size());
    for (const std::string& block : blocks) {
        const srmath::MathLayout l = srmath::layout_mathml(block);
        if (l.unsupported != 0) {
            ++st.unsupported;
            if (st.unsupported <= 3)
                std::printf("  unsupported block (%d): %.120s\n", l.unsupported, block.c_str());
            continue;
        }
        if (!l.ok) { ++st.notOk; continue; }
        // 尺寸合理：非零且不失控（防止布局算术把画布撑到几万像素）。
        CHECK(l.width > 0 && l.width < 4000);
        CHECK(l.height > 0 && l.height < 3000);
        CHECK(!l.ops.empty());
        if (st.rasterTried < maxRaster) {
            ++st.rasterTried;
            std::string uri;
            if (!srmath::raster_layout_png(l, 0xFF202020u, uri) || uri.size() < 64) ++st.rasterFail;
            if (st.rasterTried == 1) CHECK(uri.rfind("data:image/png;base64,", 0) == 0);
        }
    }
    return st;
}

} // namespace

int main() {
    const std::string dir = std::string(SR_TESTDATA_DIR) + "/tests/mathml/pages/";

    // ---- 1) 页面级回归 ----
    struct PageCase { const char* file; int minBlocks; int maxRaster; };
    const PageCase pages[] = {
        { "mozilla_test.html", 25, 12 },
        { "browser_presentation.html", 18, 12 },
        { "w3c_mathml3_examples.html", 400, 20 },
        { "prefixed_mml.html", 4, 4 },
    };
    for (const PageCase& p : pages) {
        const PageStats st = run_page(dir + p.file, p.maxRaster);
        if (st.blocks == 0) { CHECK(false); continue; }
        std::printf("%-30s blocks=%d unsupported=%d not-ok=%d raster=%d/%d\n", p.file,
                    st.blocks, st.unsupported, st.notOk, st.rasterTried - st.rasterFail,
                    st.rasterTried);
        CHECK(st.blocks >= p.minBlocks);
        CHECK(st.unsupported == 0);
        CHECK(st.rasterFail == 0);
    }

    // ---- 2) mml: 前缀：整棵子树带前缀也要排版成图形，而不是退化文本 ----
    {
        const auto plain = srmath::layout_mathml(
            "<math><mfrac><mi>a</mi><mi>b</mi></mfrac></math>");
        const auto prefixed = srmath::layout_mathml(
            "<mml:mfrac><mml:mi>a</mml:mi><mml:mi>b</mml:mi></mml:mfrac>");
        CHECK(plain.ok && prefixed.ok);
        CHECK(prefixed.unsupported == 0);
        CHECK(prefixed.width == plain.width && prefixed.height == plain.height);
    }

    // ---- 3) display=block：limits 压到运算符上下方 + 大型运算符放大；行内走右肩脚标 ----
    {
        const std::string m =
            "<munderover><mo>&#x2211;</mo><mrow><mi>i</mi><mo>=</mo><mn>1</mn></mrow>"
            "<mi>n</mi></munderover>";
        const auto blk = srmath::layout_mathml(m, nullptr, 18, true);
        const auto inl = srmath::layout_mathml(m, nullptr, 18, false);
        CHECK(blk.ok && inl.ok);
        // 上下排：更高、更窄；右肩脚标：更矮、更宽。
        CHECK(blk.height > inl.height);
        CHECK(blk.width < inl.width);

        // 大型运算符放大：∑ 的字号在 display 口径下更大。
        int blkOpSize = 0, inlOpSize = 0;
        for (const auto& op : blk.ops)
            if (op.kind == srmath::OpKind::Text && op.text == "\xE2\x88\x91")
                blkOpSize = std::max(blkOpSize, op.size);
        for (const auto& op : inl.ops)
            if (op.kind == srmath::OpKind::Text && op.text == "\xE2\x88\x91")
                inlOpSize = std::max(inlOpSize, op.size);
        CHECK(blkOpSize > inlOpSize);

        // movablelimits="false" 时行内也保持上下排。
        const auto forced = srmath::layout_mathml(
            "<munderover><mo movablelimits=\"false\">&#x2211;</mo><mn>i</mn><mn>n</mn>"
            "</munderover>", nullptr, 18, false);
        CHECK(forced.ok && forced.height > inl.height);
    }

    // ---- 4) ms 引号 / menclose 边框 / bevelled 分式 / mstyle mathcolor ----
    {
        const auto ms = srmath::layout_mathml("<math><ms>x</ms></math>");
        CHECK(ms.ok);
        CHECK(count_text_ops(ms, "\"x\"") == 1);
        const auto ms2 = srmath::layout_mathml("<math><ms lquote=\"[\" rquote=\"]\">y</ms></math>");
        CHECK(ms2.ok && count_text_ops(ms2, "[y]") == 1);

        const auto box = srmath::layout_mathml("<math><menclose notation=\"box\"><mi>x</mi></menclose></math>");
        CHECK(box.ok);
        int lines = 0;
        for (const auto& op : box.ops) if (op.kind == srmath::OpKind::HLine) ++lines;
        CHECK(lines >= 4);

        const auto longdiv = srmath::layout_mathml(
            "<math><menclose notation=\"longdiv\"><mn>42</mn></menclose></math>");
        CHECK(longdiv.ok);
        int llines = 0;
        for (const auto& op : longdiv.ops) if (op.kind == srmath::OpKind::HLine) ++llines;
        CHECK(llines == 2);   // 上横线 + 左侧斜边（不是整框）

        const auto bev = srmath::layout_mathml(
            "<math><mfrac bevelled=\"true\"><mi>n</mi><mi>k</mi></mfrac></math>");
        CHECK(bev.ok && count_text_ops(bev, "/") == 1);

        const auto colored = srmath::layout_mathml(
            "<math><mstyle mathcolor=\"#FF0000\"><mi>x</mi></mstyle></math>");
        CHECK(colored.ok && !colored.ops.empty());
        CHECK(colored.ops[0].color == 0xFFFF0000u);
        const auto inherit = srmath::layout_mathml("<math><mi>x</mi></math>");
        CHECK(inherit.ok && inherit.ops[0].color == 0u);
    }

    // ---- 5) semantics 只剩注解：TeX 源码要可见，不能空白 ----
    {
        const auto ann = srmath::layout_mathml(
            "<math><semantics><annotation encoding=\"application/x-tex\">x^2</annotation>"
            "</semantics></math>");
        CHECK(ann.ok);
        int textOps = 0;
        for (const auto& op : ann.ops) if (op.kind == srmath::OpKind::Text) ++textOps;
        CHECK(textOps >= 1);
    }

    // ---- 6) MathJax <script type="math/tex"> 改写为可见源码 ----
    {
        const std::string html =
            "<p>before</p><script type=\"math/tex\">\\frac{1}{2}</script>"
            "<script type=\"math/tex; mode=display\">\n\\int_0^1 x\\,dx\n+\\frac{1}{2}\n</script>"
            "<script type=\"text/javascript\">var x = 1;</script><p>after</p>";
        const std::string out = srmath::rewrite_mathjax_scripts(html);
        CHECK(out.find("math-tex-source") != std::string::npos);
        CHECK(out.find("\\frac{1}{2}") != std::string::npos);
        CHECK(out.find("\\int_0^1 x\\,dx") != std::string::npos);
        CHECK(out.find("<br/>") != std::string::npos);            // 多行 TeX 保留换行
        CHECK(out.find("type=\"text/javascript\"") != std::string::npos);  // 普通脚本原样
        CHECK(out.find("<p>before</p>") != std::string::npos);
        CHECK(out.find("<p>after</p>") != std::string::npos);

        // 空 TeX：给 "[math]" 占位，不留空白；无 script 时原样返回。
        const std::string emptyTex = srmath::rewrite_mathjax_scripts(
            "<script type=\"math/tex\">   </script>");
        CHECK(emptyTex.find("[math]") != std::string::npos);
        const std::string untouched = "<p>no script here</p>";
        CHECK(srmath::rewrite_mathjax_scripts(untouched) == untouched);
    }

    // ---- 7) 未知元素与空输入：降级为子序列 / 不崩 ----
    {
        const auto unk = srmath::layout_mathml("<math><mfoo><mi>x</mi><mo>+</mo><mn>1</mn></mfoo></math>");
        CHECK(unk.unsupported >= 1);
        CHECK(unk.ok);           // 子序列仍可绘制
        CHECK(unk.alt == "x+1");
        const auto empty = srmath::layout_mathml("");
        CHECK(!empty.ok);
        const auto broken = srmath::layout_mathml("<math><mfrac><mi>a</mi>");
        CHECK(!broken.ok || broken.width >= 0);   // 不崩即可
    }

    // ---- 8) 行内公式高度 vs 正文行高（「钳高不撑行盒」的数字口径） ----
    {
        struct Sample { const char* name; const char* mml; };
        const Sample samples[] = {
            { "plain x", "<mi>x</mi>" },
            { "x squared", "<msup><mi>x</mi><mn>2</mn></msup>" },
            { "sqrt(x+1)", "<msqrt><mi>x</mi><mo>+</mo><mn>1</mn></msqrt>" },
            { "fraction a/b", "<mfrac><mi>a</mi><mi>b</mi></mfrac>" },
        };
        const int fs = 16;   // 默认正文字号
        for (const Sample& s : samples) {
            const auto l = srmath::layout_mathml(s.mml, nullptr, fs, false);
            std::printf("inline height %-13s = %3d px | 正文行高 1.6=%.1f 1.75=%.1f px\n",
                        s.name, l.height, fs * 1.6f, fs * 1.75f);
        }
    }

    if (g_fail == 0) std::printf("test_mathml_pages: OK\n");
    else std::printf("test_mathml_pages: %d FAIL\n", g_fail);
    return g_fail == 0 ? 0 : 1;
}
