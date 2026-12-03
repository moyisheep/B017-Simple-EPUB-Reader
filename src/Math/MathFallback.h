// MathFallback.h —— 离线公式兜底（A 路线）中性层
//
// 在文档预处理阶段扫描 HTML 中的 MathML（<math>…</math>）与常见 TeX 脚本形态，
// 把受支持子集离线转成静态图片（本批走内联 SVG，data:image/svg+xml;base64 的 <img>），
// 交 litehtml 正常排版；超出子集的结构原样降级为纯文本 alt，不伪造图形。
//
// 平台中性：仅标准 C++17/20，无 wx / Win32 / 网络 / 进程 / JS 引擎依赖。
#pragma once

#include <string>

namespace srmath {

struct MathReplaceStats {
    int mathml_blocks = 0;    // 扫描到的 <math> 块数
    int rendered = 0;         // 成功转成静态图
    int fallback_text = 0;    // 超子集降级为纯文本
    int tex_blocks = 0;       // <script type="math/tex|x-latex"> 块数（本批计数留档，未转换）
};

struct MathReplaceResult {
    std::string html;
    MathReplaceStats stats;
};

// 扫描整段 HTML，把可转换的 <math> 替换为 <img class="sr-math" src="data:…" alt="…">；
// 不可转换的保留其文本 alt。TeX 脚本块本批不转换，仅计数。
MathReplaceResult replace_mathml(const std::string& html);

// 单段 MathML 片段 → SVG 字符串；*alt_out 回填可读文本。不支持时返回空串。
std::string mathml_to_svg(const std::string& mathml, std::string* alt_out);

} // namespace srmath
