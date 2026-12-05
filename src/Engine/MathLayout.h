// MathLayout.h —— MathML 子集 → 中性布局图元（自有栅格化兜底，无 Skia/JS/平台依赖）
//
// 本层只做解析与几何排版，产出与渲染后端无关的绘制图元（MathOp）；具体光栅化
// 由后端注入的 RasterFn 完成（Skia 实现见 src/render/MathRasterSkia）。超出子集的
// 结构降级为可读纯文本并计数，不伪造图形。
//
// 支持子集：mrow / mfrac / msqrt / mroot / msup / msub / msubsup /
//           munder / mover / munderover / mtable / mtr / mtd / mfenced /
//           mspace / mstyle / mphantom / mpadded / menclose / mmultiscripts /
//           semantics / maction / merror / ms / mi / mn / mo / mtext。
// 属性：display（块级由 rewrite_math 处理）/ mathvariant / scriptlevel /
//       linethickness / open/close/separators / width/height/depth /
//       columnalign / rowspan / columnspan。
// 超子集结构：rewrite_math 不栅格化，按 alt 文本降级（不伪图）。
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace srmath {

// 栅格 PNG 内边距（逻辑 px）；rewrite_math 的 img width/height 与本常量同源。
constexpr int kRasterPad = 6;

enum class OpKind {
    Text,     // 文本：x,y=基线；text；size=字号
    HLine,    // 分数线 / 根号顶线 / menclose 边：x1,y1,x2,y2；thick=线宽
    Radical,  // 根号：x,yTop,w,h（painter 画 √ 与覆盖顶线）
};

struct MathOp {
    OpKind kind = OpKind::Text;
    int x = 0, y = 0;       // 文本基线 / 根号原点
    int x1 = 0, y1 = 0;     // 线段起点
    int x2 = 0, y2 = 0;     // 线段终点 / 根号右下角
    int size = 18;
    int thick = 1;          // HLine 线宽
    bool bold = false;      // 文本粗体（mathvariant bold 类）
    bool italic = false;    // 文本斜体（mi 单字符默认 / mathvariant italic）
    std::string text;
};

struct MathLayout {
    int width = 0;
    int height = 0;
    int baseline = 0;
    std::vector<MathOp> ops;
    std::string alt;          // 可读纯文本（降级 / alt 属性）
    int unsupported = 0;      // 超子集元素计数
    bool ok = false;          // 是否产出了可绘制内容
};

// 可选真实字体度量（原生 el_math 用）：未提供时沿用内置估算字宽。
// width(text,fs,bold,italic) 返回文本宽度；ascent/descent 为基线上下高度。
struct TextMetrics {
    std::function<int(const std::string& text, int fs, bool bold, bool italic)> width;
    std::function<int(int fs, bool bold, bool italic)> ascent;
    std::function<int(int fs, bool bold, bool italic)> descent;
};

// 解析单段 MathML 片段（不含外层 <math> 标签亦可）并排版为图元。
// metrics 非空时按真实字体度量排版；root_fs 为根字号（默认 18）。
// 空 / 非法输入返回 ok=false、alt 回填可得文本，不抛异常。
MathLayout layout_mathml(const std::string& mathml, const TextMetrics* metrics = nullptr,
                         int root_fs = 18);

struct MathRewriteStats {
    int mathml_blocks = 0;
    int rendered = 0;
    int fallback_text = 0;
};

// 光栅回调：把 layout 转成可注入 <img> 的 data URI；返回 false 表示不可用，走文本降级。
using RasterFn = std::function<bool(const MathLayout&, std::string& data_uri_out)>;

struct MathRewriteResult {
    std::string html;
    MathRewriteStats stats;
};

// 扫描整段 HTML，把可栅格化的 <math> 替换为 <img class="sr-math" ...>；
// 不可栅格化的保留可读文本 <span class="sr-math-fallback">。raster 为空时全部降级。
MathRewriteResult rewrite_math(const std::string& html, const RasterFn& raster);

// 内联 <svg> 栅格回调：把整段 SVG 源码栅格化为可注入 <img> 的 data URI；返回 false
// 表示后端不可用（lunasvg 缺失/渲染失败），调用方保留原始内联标记降级。
using SvgRasterFn = std::function<bool(const std::string& svg_text, std::string& data_uri_out)>;

struct SvgRewriteStats {
    int svg_blocks = 0;
    int rendered = 0;
    int fallback = 0;
};

struct SvgRewriteResult {
    std::string html;
    SvgRewriteStats stats;
};

// 扫描整段 HTML，把内联 <svg>…</svg> 经 raster 栅格化为 <img class="sr-svg" ...>；
// raster 为空或失败时保留原始内联标记（litehtml 不识别则不绘制，不伪造图形）。
SvgRewriteResult rewrite_svg(const std::string& html, const SvgRasterFn& raster);

// P0-2（docs/epub-load-diagnosis-2026-12-03.md §2）：lunasvg 的 loadFromData 无
// base-URI 参数，Calibre 封面等 <svg><image xlink:href="相对路径"/></svg> 无法解析，
// 整页空白。由宿主提供取图回调（按当前章目录解包），本层把相对 href 转成 data URI。
// href 为原始属性值（未解析）；返回 false（缺图/不可取）时保留原 href，不崩。
using SvgImageBytesFn = std::function<bool(const std::string& href, std::vector<uint8_t>& bytes_out)>;

// 仅扫描 <svg>…</svg> 块内 <image> 的 xlink:href / href：
// 相对路径取字节 → data:<mime>;base64,... 内联；非 SVG 块、绝对 URL、已是 data URI、
// 取图失败一律原样保留。供 rewrite_svg 前预处理（缓存命中时 data URI 已固化）。
std::string inline_svg_external_images(const std::string& html, const SvgImageBytesFn& resolver);

// base64 解码（忽略空白；非法字符跳过）；返回解码字节。供图片通道解析 data: URI。
std::vector<std::uint8_t> b64_decode(const std::string& in);

// 若 url 形如 data:<mediatype>;base64,<payload>，解码 payload 写入 out 并返回 true；
// 非 data: URI 或解析失败返回 false（out 保持空）。
bool decode_data_uri(const std::string& url, std::vector<std::uint8_t>& out);

} // namespace srmath
