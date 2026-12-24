// StatusFields.height —— 状态栏字段自适应裁剪（纯标准库，零 wx，可无头测试）。
//
// 状态栏 v3（UI 重设计批 5）把「字段选择 + 窄窗口丢弃」从 wx 绘制代码里抽出：
// 调用方给出字段段、可用宽度与测量函数，本头负责按重要性逆序丢弃可牺牲字段，
// 直到总宽放得下；页码/总进度等关键字段永不丢弃。
//
// 2026-12-23（SIMP-75，spec §22 + SIMP-74 实测口径）：
//   · 字段分三组（位置 / 排版 / 性能），组内用 `  ·  `，组间 32 DIP；
//   · 降级三档：完整 → 短值（kShedDetail）→ 微形（kShedMicro，值+单位）→ 丢弃；
//   · 数字等宽：数值尾部进固定槽（numeric_slot），值变长不改变本段宽度。
#pragma once

#include <functional>
#include <string>
#include <vector>

namespace status_fields {

struct Seg {
    std::string key;    // 持久化字段键（page/progress/zoom/...）
    std::string text;   // 已本地化的显示文本
    // 非空 = 这一段的「短形」（省掉明细），宽度不够时先降级成它，而不是把整段丢掉。
    // 例：帧率段完整形是 `帧率：60 (均 59 · 高 62 · 低 55)`，短形是 `帧率：60`。
    std::string short_text;
    // 非空 = 「微形」：只剩值+单位（`60` / `5.0ms`），短形也放不下时再降一档。
    std::string micro_text;
    // 非空且是 text 的后缀 = 本段的数值尾部，绘制时进固定槽右对齐（等宽数字）。
    std::string value;
};

// dropOrder 里的哨兵：轮到它时把各段的明细降级成 short_text，再继续按后面的顺序丢字段。
// 它不是字段，不会出现在 segs 里；「明细最后才省」这条顺序由它在 dropOrder 里的位置表达。
inline const char* const kShedDetail = "*detail*";
// 第二个哨兵：短值仍放不下时降成微形（值+单位），之后才轮到丢整段。
inline const char* const kShedMicro = "*micro*";

// 三组（spec §22）：位置 / 排版 / 性能。组内用分隔符，组间用 32 DIP 间距表达边界。
inline const char* group_of(const std::string& key)
{
    if (key == "section" || key == "page" || key == "progress") return "pos";
    if (key == "frame_rate" || key == "render_speed" || key == "open_time") return "perf";
    return "layout";
}

using Measure = std::function<int(const std::string&)>;
using SegWidth = std::function<int(const Seg&)>;

// 把「文本测量」适配成 fit/row_width 需要的「段测量」（无数字槽时的口径）。
inline SegWidth text_width(const Measure& measure)
{
    return [measure](const Seg& s) { return measure(s.text); };
}

// 相邻两段的间距：跨组 groupGap，组内 sepGap。
inline int gap_between(const Seg& a, const Seg& b, int sepGap, int groupGap)
{
    return std::string(group_of(a.key)) == group_of(b.key) ? sepGap : groupGap;
}

// 段总宽 = 各段宽 + 段间间距（组内 sepGap / 组间 groupGap）。
inline int row_width(const std::vector<Seg>& segs, const SegWidth& width, int sepGap, int groupGap)
{
    int w = 0;
    for (size_t i = 0; i < segs.size(); ++i) {
        if (i) w += gap_between(segs[i - 1], segs[i], sepGap, groupGap);
        w += width(segs[i]);
    }
    return w;
}

// 数字槽模板：'9' 是数字位，其余字符按原字宽计。槽宽与当前值无关 ⇒ 值变长不位移。
// 只给「会自动变化」的字段（位置三档 + 性能两档）；设置类字段只在用户操作时变，不进槽。
inline const char* numeric_slot(const std::string& key)
{
    if (key == "section") return "99/999";
    if (key == "page") return "99-99/999";   // 跨页显示 "12-13/200"：槽要预留最宽形态，否则翻到跨页时布局位移
    if (key == "progress") return "999.9%";
    if (key == "frame_rate") return "999";
    if (key == "render_speed") return "99.9ms";
    return nullptr;
}

// 槽宽：数字位按 digit_w（本帧最宽数字的实测宽）计，非数字位按实测宽计。
inline int slot_width(const std::string& slot, int digit_w, const Measure& measure)
{
    int w = 0;
    for (char c : slot) {
        if (c >= '0' && c <= '9') w += digit_w;
        else w += measure(std::string(1, c));
    }
    return w;
}

// 按 dropOrder 顺序丢弃字段，直到总宽 <= avail 或无可丢字段。
// keepKeys 内的字段（页码/总进度）永不丢弃。
inline std::vector<Seg> fit(std::vector<Seg> segs, int avail, const SegWidth& width,
                            const std::vector<std::string>& dropOrder,
                            const std::vector<std::string>& keepKeys,
                            int sepGap, int groupGap)
{
    auto is_keep = [&](const std::string& k) {
        for (const auto& kk : keepKeys)
            if (kk == k) return true;
        return false;
    };
    for (const auto& dk : dropOrder) {
        if (row_width(segs, width, sepGap, groupGap) <= avail) break;
        if (dk == kShedDetail) {
            for (auto& s : segs)
                if (!s.short_text.empty() && s.short_text != s.text) s.text = s.short_text;
            continue;
        }
        if (dk == kShedMicro) {
            for (auto& s : segs)
                if (!s.micro_text.empty() && s.micro_text != s.text) s.text = s.micro_text;
            continue;
        }
        for (size_t i = 0; i < segs.size(); ++i) {
            if (segs[i].key != dk) continue;
            if (is_keep(segs[i].key)) break;
            segs.erase(segs.begin() + static_cast<long>(i));
            break;
        }
    }
    return segs;
}

} // namespace status_fields
