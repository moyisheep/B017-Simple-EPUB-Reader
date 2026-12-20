#include "BookPosition.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace bookpos {
namespace {

int clamp_spine(int spine, int count)
{
    if (count <= 0) return 0;
    return std::clamp(spine, 0, count - 1);
}

int64_t clamp_offset(int64_t offset, size_t size)
{
    if (offset < 0) return 0;
    const int64_t limit = static_cast<int64_t>(size);
    return offset > limit ? limit : offset;
}

bool is_space(char c)
{
    return c == ' ' || c == '\n' || c == '\r' || c == '\t';
}

// 迁移只比内容，不比对两侧留白：排版差异会改留白，不改正文。
std::string trimmed(const std::string& s)
{
    size_t a = 0;
    size_t b = s.size();
    while (a < b && is_space(s[a])) ++a;
    while (b > a && is_space(s[b - 1])) --b;
    return s.substr(a, b - a);
}

std::string note_for(const char* reason, int spine, const std::string& anchor)
{
    std::string note = reason;
    note += " spine=";
    note += std::to_string(spine);
    if (!anchor.empty()) {
        note += " anchor=";
        note += anchor.substr(0, 12);
    }
    return note;
}

} // namespace

Resolved resolve(const Position& previous, const IChapterText& text,
                 uint32_t currentVersion, const Limits& limits)
{
    Resolved out;
    const int count = std::max(0, text.chapter_count());
    if (count <= 0) {
        out.located = false;
        out.note = "结构为空（chapter_count=0）";
        return out;
    }

    // 版本相同，或旧记录（0 = 无版本信息）：原地恢复。旧记录的可信度由宿主
    // 自己的三级降级决定，本函数只把能给的偏移/比例换算出来，不改判定。
    if (previous.structureVersion == 0 || previous.structureVersion == currentVersion) {
        out.spine = clamp_spine(previous.spine, count);
        const std::string plain = text.chapter_plain(out.spine);
        if (previous.chapterOffset >= 0) {
            out.chapterOffset = clamp_offset(previous.chapterOffset, plain.size());
            out.located = true;
        } else if (previous.ratio >= 0.0f) {
            out.chapterOffset = static_cast<int64_t>(std::clamp(previous.ratio, 0.0f, 1.0f) *
                                                     static_cast<float>(plain.size()));
            out.located = true;
        } else {
            out.chapterOffset = 0;
            out.located = false;
        }
        return out;
    }

    // 跨结构版本：比例决定"附近"，指纹决定"那一段"。
    out.migrated = true;
    const float inner = previous.ratio >= 0.0f ? std::clamp(previous.ratio, 0.0f, 1.0f) : 0.0f;
    int expected = previous.spine;
    if (previous.spineCount > 0) {
        const double progress =
            (static_cast<double>(previous.spine) + static_cast<double>(inner)) /
            static_cast<double>(previous.spineCount);
        expected = static_cast<int>(std::llround(progress * static_cast<double>(count)));
    }
    expected = clamp_spine(expected, count);
    out.spine = expected;

    const std::string anchor = trimmed(previous.context);
    if (anchor.size() < limits.minContext) {
        out.chapterOffset = 0;
        out.located = false;
        out.note = note_for("无可用上下文指纹，落到章首", expected, anchor);
        return out;
    }

    // 由近到远的候选顺序（同一章只出现一次）。
    std::vector<int> order;
    order.reserve(static_cast<size_t>(std::max(1, limits.maxWindow)) * 2 + 1);
    order.push_back(expected);
    for (int step = 1; step <= limits.maxWindow &&
                       static_cast<int>(order.size()) < count; ++step) {
        if (expected + step < count) order.push_back(expected + step);
        if (expected - step >= 0) order.push_back(expected - step);
    }

    // 章内片段可能重复：取离"按比例期望位置"最近的那一处。
    const auto search = [&](size_t limit, Resolved& hit) {
        const size_t upto = std::min(order.size(), limit);
        for (size_t i = 0; i < upto; ++i) {
            const int spine = order[i];
            const std::string plain = text.chapter_plain(spine);
            const double want = static_cast<double>(inner) * static_cast<double>(plain.size());
            size_t best = std::string::npos;
            double bestDist = 0.0;
            size_t from = 0;
            while ((from = plain.find(anchor, from)) != std::string::npos) {
                const double dist = std::fabs(static_cast<double>(from) - want);
                if (best == std::string::npos || dist < bestDist) {
                    best = from;
                    bestDist = dist;
                }
                ++from;
            }
            if (best != std::string::npos) {
                hit.spine = spine;
                hit.chapterOffset = static_cast<int64_t>(best);
                return true;
            }
        }
        return false;
    };

    size_t nearCount = 0;
    for (const int spine : order)
        if (std::abs(spine - expected) <= limits.window) ++nearCount;

    Resolved hit;
    if (search(nearCount, hit) || search(order.size(), hit)) {
        out.spine = hit.spine;
        out.chapterOffset = hit.chapterOffset;
        out.located = true;
        return out;
    }

    out.chapterOffset = 0;
    out.located = false;
    out.note = note_for("上下文指纹在附近章节未找到，落到章首", expected, anchor);
    return out;
}

} // namespace bookpos
