// RubyMarkup.h —— 把 <ruby> 注音改写成引擎能排版的两行内联块
//
// 为什么需要：litehtml 没有 ruby 布局，`<ruby>髮<rt>fā</rt></ruby>` 会退化成
// 「基字 + 注音」的连续行内文本 —— 读者看到「髮fā绘」，注音混进正文，比不显示更糟。
//
// 改写形状（纯行内，不含原子行内块）：
//   髮<span style="font-size:55%;line-height:1;position:relative;
//               top:-1.40em;left:-1.4em;white-space:nowrap">fā</span>
//     <span style="line-height:1.55">&#8203;</span>
// 为什么用 position:relative 的 top 而不是 vertical-align：本引擎只认 vertical-align 的
// 关键字，长度值不生效（实测 0.75em~2.6em 抬高量恒为 0）。
// 为什么不用 display:inline-block：一条更早的观察（内联块在两端对齐的行里被排到行外）
// 后来**未能复现**——隔离测试里内联块位置正确（justify 与 left 一致、在内容框内）。
// 所以这里选纯行内变换不是因为它「坏」，而是因为它更简单可测：不需要内层 block、
// 宽度与位置都由同一套盒模型算出。
// 语义代价（实测记录，勿当承诺）：
//   * 基字是普通行内文本：字号、advance、字形都不变；
//   * 注音按 55% 字号画在基字上方，横向居中量按「每字 0.25 基字 em」估算，是近似值；
//   * 行尾那个零宽空格把含注音的行行盒抬到 1.55em，注音不会压到上一行；
//   * 注音在排版流里仍占它自己的宽度（用 relative 偏移压回基字上方），
//     因此该处行宽会略增（1~4 个拉丁字母 ≈ 0.3~1.2 基字 em）。
#pragma once

#include <string>

namespace bookcss {

// 就地改写 HTML 里的 <ruby> 片段。：
//   * <rt>/<rtc> 内容移到基字上方的小字块；
//   * <rp> 连同内容丢弃（它是给不支持 ruby 的浏览器看的括号）；
//   * 没有 <rt> 的 <ruby> 只保留基字；
//   * `<ruby>` 标签不配对时整段原样保留（不做半截改写）。
void rewrite_ruby(std::string& html);

} // namespace bookcss
