// StatsMarkdown.h — F13：阅读统计 Markdown 导出（中性纯标准库模块，双平台同源）。
//
// 与 stats_csv 共用同一份 stats_csv::Report 数据面（宿主 build_csv_report 映射），
// 本模块只做「Report → Markdown 文本」拼装，不接触 wx / sqlite / 平台路径。
// 输出为 UTF-8 无 BOM 的 GitHub 风格表格（GFM），空数据仍输出标题与表头，不崩。
#pragma once

#include "StatsCsv.h"
#include "../Core/DurationFormat.h"

#include <string>

namespace stats_markdown {

// Markdown 表格单元格转义：竖线 / 换行 / 回车替换为安全形式，避免破坏表格结构。
std::string escape_cell(const std::string& raw);

// 拼装完整 Markdown 报告（标题 + 生成时间 + 总览表 + 书目表 + 近 7 日表）。
// 时长文案由 dur 表给出（宿主传 duration_format::from_lang()，与页面同一张语言表）。
std::string build_report(const stats_csv::Report& r, const duration_format::Words& dur);

} // namespace stats_markdown
