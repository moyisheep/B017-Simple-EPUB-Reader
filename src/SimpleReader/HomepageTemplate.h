#pragma once

// 首页（伪书扉页）模板渲染：纯标准库、零平台/WX 依赖，两平台与无头测试可链接。
//   - res/homepage.html 为设计语料（占位符 {{key}}），运行时由宿主注入 Theme token /
//     文案 / 统计数据；HTML 内不嵌 JS。
//   - 模板缺失/损坏时 render() 回退 fallback() 内置最简版，仅防崩溃，不承载设计。

#include <string>
#include <cstdint>

namespace sr_homepage {

struct Vars {
    // Theme token（hex8 颜色串，由宿主从 theme::current() 注入）
    std::string bg;
    std::string text;
    std::string text2;
    std::string accent;
    std::string border;
    std::string card;
    // 文案（双语经 lang 层解析后注入）
    std::string title;
    std::string subtitle;
    std::string secTime;
    std::string secBooks;
    std::string secGuide;
    std::string hint;
    // 动态统计
    std::string totalTime;
    std::string bookCount;
    // 使用指引三条
    std::string guideMenu;
    std::string guideDrag;
    std::string guideDblclick;
};

// 人话时长：zh=true → "X 小时 Y 分钟"（零值分段省略）；否则英文 "Xh Ym"。
std::string format_total_time(int64_t sec, bool zh);

// 用 vars 替换 tpl 内 {{key}} 占位符；tpl 为空或损坏（缺 {{title}} 标记）时回退内置最简版。
std::string render(const std::string& tpl, const Vars& v);

// 内置兜底最简版（仅防崩溃，不承载视觉设计）。
std::string fallback(const Vars& v);

}  // namespace sr_homepage
