// CssCompat.h —— 把书源 CSS 归一化到 litehtml 能听懂的名字（SIMP-12）
//
// 为什么需要：litehtml 的属性识别是一张固定的 string_id 表（third_party/litehtml/
// include/litehtml/string_id.h）。表里没有的属性名会被**静默丢弃**——不报错、不生效，
// 读者只看到「排版跟原书不一样」。语料实测（367 本）里最常见的两类：
//   1) 带厂商前缀的写法：`-webkit-border-radius`、`-moz-box-sizing`、`-o-border-radius`，
//      而它们的无前缀形式引擎是支持的 —— 纯名字问题，归一化即可生效；
//   2) 分轴溢出：`overflow-x` / `overflow-y`，引擎只认 `overflow`。
//
// 只做「改个名字就能生效」的事，不做语义近似之外的解释：
//   * 前缀属性仅当**无前缀名**在支持集内时改写（`-webkit-transform` 不改，因为
//     transform 本身不支持，改了也是空写）；
//   * `overflow-x`/`overflow-y` 折叠成 `overflow` 属近似：单轴声明会同时作用到两轴。
//     对阅读器这是可接受的（我们从不做「一轴隐藏一轴滚动」的排版），但必须在报告里写明。
//
// 不处理：标签选择器、注释、字符串、url()、@ 规则前导、简写展开（那是 litehtml 的事）。
#pragma once

#include <string>

namespace bookcss {

// 返回归一化后的 CSS 文本。输入非 CSS（例如纯文本）时原样返回。
std::string normalize(const std::string& css);

// 便于测试/诊断：判断某个属性名是否会被归一化，以及归一化成什么。
// 返回空串表示不改写。
std::string map_property(const std::string& name);

// 归一化 HTML 里的 <style>…</style> 内容与 style="…" 属性值（不动其余 HTML）。
// 两条路径都要覆盖：书里既有把前缀属性写进 <style> 的，也有直接写进行内 style 属性的。
// MOBI 把 head 里的 <style> 提前贴回正文前部，这条路径走的正是内联 CSS。
// 实现（CssCompat.cpp:222）在 bookcss 命名空间内，声明必须同域，否则调用方
// bookcss::normalize_inline_styles 报 C2039。
void normalize_inline_styles(std::string& html);

} // namespace bookcss
