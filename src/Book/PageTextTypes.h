// PageTextTypes.h — 页族书（DjVu）划选用的纯数据文本行结构。
// 下沉到 Book 域：Book.h 的 get_page_text_lines 接口只依赖本头，
// 避免 Book 反向包含 Core/SelectionModel.h。
#pragma once

#include <string>
#include <vector>

namespace sel {

// 页面文本行（TXT zone）：矩形为归一化页面坐标（左上原点，[0,1]），无单位。
struct PageTextWord {
    float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
    std::string text;
};
struct PageTextLine {
    float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
    std::string text;
    std::vector<PageTextWord> words;   // 词级区域（可选，DjVu TXTa/TXTz 有 WORD 子区时填充）
};

} // namespace sel
