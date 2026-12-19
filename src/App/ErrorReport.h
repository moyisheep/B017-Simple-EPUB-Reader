#pragma once

// ErrorReport.h —— 错误信息 → 人可读文本 / 错误页 HTML 片段（App 层，零 wx）。
//
// 拆出来的理由：同一份失败信息有三处消费方——错误页、`sr://error/copy` 写剪贴板、
// 日志/缺陷报告。措辞与字段顺序必须一致，所以收敛成纯函数，可无头单测。
//
// 输入是 notify::LoadFailureInfo（跨平台契约面）：stage / code / file / message / detail / kind。
// 阶段名的**用户可见文案**走 lang 表（msg.err.stage.*），英文稳定名走 bookfail::stage_name()。

#include <string>

#include "NotifyPayload.h"

namespace errorreport {

// 错误页需要的片段（结构见 docs/design/ui-style.md §10.5）：
//   facts  —— 事实表 5 行：阶段 / 文件 / 格式 / 条目 / 错误码（空字段不出行）。
//             用 <div class="sr-facts-row"> 而不是 <table>：表在长路径下会把容器撑破，
//             且规范已把事实表定成「左竖线 + 行分隔」的账本样式。
//   detail —— 技术细节（<pre> 内容）。按 88 半角字符折行，并在 / \ : ; . , 与 CJK
//             边界做二次断开：当前 litehtml 无 word-break，不预折行必溢出。
std::string facts_html(const notify::LoadFailureInfo& failure);
std::string detail_text(const notify::LoadFailureInfo& failure);

// 折叠条右侧摘要：`E0112 · book.epub`（错误码 + 文件名，二者皆空则空串）。
std::string detail_summary(const notify::LoadFailureInfo& failure);

// 眉行右侧：`EPUB · 2026-12-19 20:41`。when 为空则只出格式。
std::string head_meta(const std::string& file, const std::string& when);

// 由文件后缀推断的格式名（EPUB/MOBI/AZW3/PDF/DJVU/CHM/CBZ/CBR/TXT/HTML/MD/…）；
// 认不出返回空串。
std::string format_name(const std::string& file);

// 可复制全文（剪贴板/缺陷报告）。time_text 由调用方给（可为空 → 不输出时间行）。
std::string report_text(const notify::LoadFailureInfo& failure, const std::string& time_text);

// 用户可见的阶段名（本地化）；未知阶段返回空串。
std::string stage_label(int stage);

// 按列软换行（UTF-8 安全：不会切断多字节字符）。空串返回空串。
std::string wrap_columns(const std::string& text, std::size_t columns);

} // namespace errorreport
