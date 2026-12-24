// GotoResolver.height —— 快速跳转（Ctrl+G）的输入解析：纯标准库、零 UI、可无头测试。
//
// 支持三种目标：
//   - 页码：`123`（仅页族书 PDF/CBZ/DjVu，spine 单位就是页）
//   - 百分比：`35%`（流式与页族书都可用）
//   - 章节号：`12`、`第12章`、`第12回`、`12章`（按目录顺序的第 N 章）
//
// 纯数字的歧义处理（用户要求二选一并写清理由，这里取「双解释 + 让用户选」）：
//   - 页族书：`300` 同时给出「跳到第 300 页」与「跳到第 300 章」两个候选，
//     默认选中页码候选（页族书里页码是读者直接可数的坐标，章节号在那类书上反而少见）；
//   - 流式书：没有页码，`300` 只给「第 300 章」；百分比必须带 `%`，
//     否则「35」会被理解成第 35 章——这是读者最可能的意图。
#pragma once

#include <string>
#include <vector>

namespace goto_jump {

enum class Kind { page, percent, chapter };

struct Candidate {
    Kind kind = Kind::chapter;
    int page = 0;        // kind==page 时有效（1 起）
    int chapter = 0;     // kind==chapter 时有效（1 起，按目录顺序）
    double ratio = 0.0;  // kind==percent 时有效（0..1）
    std::string label;   // 候选行文案（人话，可直接显示）
};

struct Result {
    std::vector<Candidate> candidates;  // 空 = 不可跳转
    std::string error;                  // 非空 = 给用户看的原因（人话）
    bool ok() const { return !candidates.empty() && error.empty(); }
};

// input：用户输入框原文；paged_book：该书 spine 是否就是一页（PDF/CBZ/DjVu）；
// page_count / chapter_count：可跳转上限（章节数 = 目录可导航条目数）。
Result resolve(const std::string& input, bool paged_book, int page_count, int chapter_count);

// 纯数字的默认候选下标（页族书 = 页码候选，其余 = 章节候选）。无候选时返回 -1。
int default_candidate_index(const Result& r, bool paged_book);

} // namespace goto_jump
