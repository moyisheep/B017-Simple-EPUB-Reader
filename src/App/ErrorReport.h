#pragma once

// ErrorReport.height —— 错误信息 → 人可读文本 / 错误页 HTML 片段（App 层，零 wx）。
//
// 拆出来的理由：同一份失败信息有三处消费方——错误页、`sr://error/copy` 写剪贴板、
// 日志/缺陷报告。措辞与字段顺序必须一致，所以收敛成纯函数，可无头单测。
//
// 输入是 notify::LoadFailureInfo（跨平台契约面）：stage / code / file / message / detail / kind。
// 阶段名的**用户可见文案**走 lang 表（msg.err.stage.*），英文稳定名走 bookfail::stage_name()。

#include <string>

#include "NotifyPayload.h"

namespace errorreport {

// 错误页需要的两段 HTML 片段：
//   meta —— 错误码 / 阶段 / 涉及文件（表格行，空字段不出行）
//   tech —— 技术细节（<pre> 内容，已做 80 列软换行：当前 litehtml 无 word-break，
//           超长路径不会自动断行，必须先手动折行，否则会撑破容器）
std::string meta_rows(const notify::LoadFailureInfo& failure);
std::string tech_block(const notify::LoadFailureInfo& failure);

// 可复制全文（剪贴板/缺陷报告）。time_text 由调用方给（可为空 → 不输出时间行）。
std::string report_text(const notify::LoadFailureInfo& failure, const std::string& time_text);

// 用户可见的阶段名（本地化）；未知阶段返回空串。
std::string stage_label(int stage);

// 错误页上那一行文件路径：够短就整条显示；超长收敛成「最近一级目录 + 文件名」，
// 还超就再砍父目录前缀（保留文件名，前缀用 "..." 表示省略）。max_len 是字节上界，
// 页面按 52 定值（错误页契约 §11：单行、不折行、不撑破容器）。
std::string shorten_path(const std::string& path, std::size_t max_len = 52);

// 按列软换行（UTF-8 安全：不会切断多字节字符）。空串返回空串。
std::string wrap_columns(const std::string& text, std::size_t columns);

} // namespace errorreport
