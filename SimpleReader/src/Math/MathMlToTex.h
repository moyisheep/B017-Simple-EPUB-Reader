// MathMlToTex.h —— MathML → TeX 最小子集转换器（中性层）
//
// 背景：离线环境无现成 MathML→LaTeX 方案可用（见 docs/reports/katex-integration.md §4），
// 本模块在纯标准库内把常见 MathML 结构映射为 KaTeX 可接受的 TeX 字符串；
// 超出子集的结构降级为可读纯文本并计数，不抛异常、不崩页。
//
// 支持子集：mrow / mfrac / msqrt / msup / msub / msubsup / munderover /
//           mtable / mtr / mtd / mi / mn / mo（含常见希腊字母与运算符映射表）。
// 平台中性：仅标准 C++，无 wx / Win32 / 网络 / 进程 / JS 引擎依赖。
#pragma once

#include <string>

namespace srmath {

struct MmlTexResult {
    std::string tex;       // 转换出的 TeX；超子集或失败时为空
    std::string plain;     // 可读纯文本（降级兜底 / 验收用）
    bool        ok = false;   // 是否在支持子集内成功转换
    int         unsupported = 0;  // 命中的超子集元素个数
};

// 单段 MathML 片段（<math>…</math> 内部或整段均可）→ TeX。
// 非法 / 不平衡输入返回 ok=false，plain 回填去标签后的可读文本。
MmlTexResult mathml_to_tex(const std::string& mathml);

} // namespace srmath
