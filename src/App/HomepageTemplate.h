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
    std::string inset;      // 第三层（下陷区），宿主映射 status_bg
    std::string hover;      // 悬停行底色，宿主映射 hover_bg
    // 文案（双语经 lang 层解析后注入）
    std::string title;
    std::string subtitle;
    std::string secTime;
    std::string secBooks;
    std::string secGuide;
    std::string secContinue;
    std::string secRecent;
    std::string secActions;
    std::string hint;
    // 动态统计
    std::string totalTime;
    std::string bookCount;
    std::string weekTime;
    std::string monthTime;
    std::string todayTime;
    std::string streak;
    std::string labWeek;
    std::string labMonth;
    std::string labToday;
    std::string labStreak;
    std::string labBooks;
    // 入口按钮文案
    std::string actOpen;
    std::string actStats;
    std::string actPrefs;
    std::string actFont;
    // 空状态文案
    std::string emptyTitle;
    std::string emptyText;
    std::string emptyCta;
    // 续读卡引导词
    std::string continueResume;
    // 上次阅读（精简首页唯一书目行）：标签 / 时长 / 书名 / 相对时间
    std::string labLast;
    std::string lastTime;
    std::string lastTitle;
    std::string lastMeta;
    // 使用指引三条（保留兼容；新模板不再渲染指引列表）
    std::string guideMenu;
    std::string guideDrag;
    std::string guideDblclick;
    // HTML 片段（宿主构建并转义，可空串）：续读卡 / 统计条 / 入口区 / 空状态 / 最近阅读
    std::string continueBlock;
    std::string statsBlock;
    std::string actionsBlock;
    std::string emptyBlock;
    std::string recentBlock;
    // 样式片段（UI 重设计批 2）：:root 变量块 + 共享 UI CSS（ui_css::base()）。
    std::string themeVars;
    std::string uiCss;
    // 报头品牌图标 HTML 片段（app.png 的 data URI，缺失时回落 CSS 书形）
    std::string brandMark;
};

// 人话时长：zh=true → "X 小时 Y 分钟"（零值分段省略）；否则英文 "Xh Ym"。
std::string format_total_time(int64_t sec, bool zh);

// 用 vars 替换 tpl 内 {{key}} 占位符；tpl 为空或损坏（缺 {{title}} 标记）时回退内置最简版。
std::string render(const std::string& tpl, const Vars& v);

// 内置兜底最简版（仅防崩溃，不承载视觉设计）。
std::string fallback(const Vars& v);

}  // namespace sr_homepage
