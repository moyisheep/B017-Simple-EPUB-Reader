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
// 超子集结构：rewrite_math 不栅格化，按 alt 文本降级（不伪图）；原生 el_math 未知标签
// 逐节点降级为子序列排版，仅无可绘制内容时退回 alt 文本。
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
    std::uint32_t color = 0; // mathcolor：0xAARRGGBB；0 = 继承元素颜色
    // 墨迹盒（仅 Text；相对 x 与基线，y 向下为正；无度量时 ink_known=false）。
    // 数学间隔必须按墨迹量：STIX 的 ∫ 墨迹比 advance 多 0.180em，x 的墨迹顶只有
    // 0.450em 而 A 是 0.674em ⇒ 按 ascent 量同一间隙会差 0.300em（SIMP-59 §0.3）。
    int ink_l = 0, ink_r = 0, ink_t = 0, ink_b = 0;
    bool ink_known = false;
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
    // 文本墨迹盒（px，相对笔位/基线、y 向下为正）。空 = 退化成 advance/ascent 口径。
    std::function<bool(const std::string& text, int fs, bool bold, bool italic,
                       int* l, int* t, int* r, int* b)> ink_bbox;
    // 度量身份标记（族名/字面代际的哈希）：只有相同的度量才能共用排版缓存。
    // 0 = 未知，表示用内置估算或调用方无法保证身份 —— 此时不进缓存。
    std::uint64_t tag = 0;
};

// 解析单段 MathML 片段（不含外层 <math> 标签亦可）并排版为图元。
// metrics 非空时按真实字体度量排版；root_fs 为根字号（默认 18）。
// display 对应 <math display="block">（行间公式）：只有此时 munder/mover 的
// limits 才把上下限放到运算符上下方、大型运算符才放大；行内按右肩脚标排版。
// 空 / 非法输入返回 ok=false、alt 回填可得文本，不抛异常。
MathLayout layout_mathml(const std::string& mathml, const TextMetrics* metrics = nullptr,
                         int root_fs = 18, bool display = false);

// 排版结果缓存（进程级 LRU）：键 = (MathML 文本哈希, 根字号, 行间/行内, 度量标记)。
// 同一页里的重复公式、以及重排/缩放回退后的重算都直接命中，不再重复解析+排版。
// metrics->tag 为 0（内置估算或身份未知）时不缓存，避免跨书串用度量。
// 容量理由：一条 MathLayout 约 0.5~2 KB（图元 vector），1024 条约 1~2 MB，
// 够覆盖 10~20 页公式密集页；超出按 LRU 淘汰。
struct LayoutCacheStats {
    long hits = 0;
    long misses = 0;
    int entries = 0;
};
// 「这个标签能否呈现」的唯一判定（presentation 白名单 ∪ 语义运算符表 ∪ 语义结构表）。
// 测试用它做反向自证：语料的 unsupported 必须只由表外标签产生。
bool content_tag_presentable(const std::string& tag);
LayoutCacheStats layout_cache_stats();
void reset_layout_cache_stats();
// 清空缓存（书的 @font-face / 字面集合变化时调用：宽度口径变了）。
void clear_layout_cache();

// MathJax 式脚本降级：<script type="math/tex">…</script>（含 mode=display 变体）
// 在 JS 退役后没有渲染路径，直接留在文档里等于白屏。这里把它们改写成可见的
// TeX 源码 <span class="math-tex-source">…</span>（保留换行、转义 HTML 特殊字符），
// 保证「不空白、不崩」。非 math/tex 的 script 原样保留（JS 路径另有处理）。
std::string rewrite_mathjax_scripts(const std::string& html, const char* source_label = nullptr);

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

} // namespace srmath

// base64 / data URI 工具已提取到 DataUri.h（打破 Render→Engine 循环依赖）。
#include "DataUri.h"
