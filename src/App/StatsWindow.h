// StatsWindow.height —— 阅读统计：全自绘界面（无 HTML / litehtml）。
//
// 页面：0 概览 / 1 书目 / 2 阅读节律 / 3 章节（选中书目的章节时长）。
// 书目表虚拟化绘制（仅画可见行），表头点击排序，点击书目下钻到章节页。
#pragma once

#include <string>
#include <vector>

namespace stats_win {

void open(int page = 0);
void close();
bool is_open();

// 冒烟取证：无头渲染统计页 PNG。
// book_index >= 0 时按当前排序选中该书目并打开章节页；sort_col >= 0 时应用排序。
// current_book 非空时按「本书」作用域显示当前书（真实运行时由宿主 active book 提供）；
// win_w/win_h <= 0 时沿用旧口径 1000x740。
bool render_page_png(const std::string& path_utf8, int scroll_y, int page,
                     int book_index = -1, int sort_col = -1, int sort_desc = -1,
                     const std::string& current_book = {}, int win_w = 0, int win_h = 0,
                     int cursor_row = -1);

// 钩子自测：同一实例里按 pages 顺序快速切范围，settle_ms 后回读最终档位与显示值。
// 返回一行可断言文本：pages / final_page / days / shown_us / expected_us / loading。
std::string switch_selftest(const std::vector<int>& pages, int settle_ms);

// 钩子自测：焦点环（Tab 序列 / Enter 激活）与 hover 命中文案。
std::string input_selftest();

// 钩子自测：书目行表 / 排序行序与命中 / 排序锚点 / 章节键盘焦点（一行 key=value）。
std::string bug_selftest();
// SIMP-79：书目页 frames 帧渲染期间书名回填的全库比较次数（诊断插桩）。
std::string title_map_selftest(int frames);

// SIMP-79：导出报表装配成本（合成 books 本书，量 build_csv_report 的耗时）。
std::string export_build_selftest(int books);

// SIMP-79：悬停重绘合并（横扫 rows 行书目行，回读重绘请求数 / 耗时）。
std::string hover_sweep_selftest(int rows);

} // namespace stats_win
