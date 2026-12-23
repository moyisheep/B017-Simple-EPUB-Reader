// StatusFields.h —— 状态栏字段自适应裁剪（纯标准库，零 wx，可无头测试）。
//
// 状态栏 v3（UI 重设计批 5）把「字段选择 + 窄窗口丢弃」从 wx 绘制代码里抽出：
// 调用方给出字段段、可用宽度与测量函数，本头负责按重要性逆序丢弃可牺牲字段，
// 直到总宽放得下；页码/总进度等关键字段永不丢弃。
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
};

// dropOrder 里的哨兵：轮到它时把各段的明细降级成 short_text，再继续按后面的顺序丢字段。
// 它不是字段，不会出现在 segs 里；「明细最后才省」这条顺序由它在 dropOrder 里的位置表达。
inline const char* const kShedDetail = "*detail*";

using Measure = std::function<int(const std::string&)>;

// 段总宽 = 各段文本宽 + 段间固定间距 gap（段数 > 0 时）。
inline int total_width(const std::vector<Seg>& segs, const Measure& measure, int gap)
{
    int w = 0;
    for (size_t i = 0; i < segs.size(); ++i) {
        if (i) w += gap;
        w += measure(segs[i].text);
    }
    return w;
}

// 按 dropOrder 顺序丢弃字段，直到总宽 <= avail 或无可丢字段。
// keepKeys 内的字段（页码/总进度）永不丢弃。
inline std::vector<Seg> fit(std::vector<Seg> segs, int avail, const Measure& measure,
                            const std::vector<std::string>& dropOrder,
                            const std::vector<std::string>& keepKeys, int gap)
{
    auto is_keep = [&](const std::string& k) {
        for (const auto& kk : keepKeys)
            if (kk == k) return true;
        return false;
    };
    for (const auto& dk : dropOrder) {
        if (total_width(segs, measure, gap) <= avail) break;
        if (dk == kShedDetail) {
            for (auto& s : segs)
                if (!s.short_text.empty() && s.short_text != s.text) s.text = s.short_text;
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
