#include "ScrollMarks.h"

#include <algorithm>
#include <cmath>

namespace scrollmarks {

std::vector<Mark> chapter_marks(const std::vector<double>& prefixes, double total,
                                int trackPx, int minGapPx)
{
    std::vector<Mark> out;
    if (trackPx <= 1 || !(total > 0.0) || prefixes.size() < 2) return out;
    const int gap = std::max(2, minGapPx);
    out.reserve(prefixes.size());
    for (std::size_t i = 1; i < prefixes.size(); ++i) {
        const double g = prefixes[i];
        if (!(g > 0.0) || g >= total) continue;   // 首章起点/末章后的越界值不画
        const double norm = g / total;
        int px = static_cast<int>(std::lround(norm * static_cast<double>(trackPx)));
        px = std::clamp(px, 1, std::max(1, trackPx - 1));
        if (!out.empty() && px - out.back().trackPx < gap) {
            // 密度合并：并进前一个刻度，章数累加（hover 才能说「这一格里有 N 章」）。
            ++out.back().count;
            continue;
        }
        Mark m;
        m.norm = norm;
        m.trackPx = px;
        m.spine = static_cast<int>(i);
        m.count = 1;
        out.push_back(m);
    }
    return out;
}

int mark_at(const std::vector<Mark>& marks, int trackPx)
{
    if (marks.empty()) return -1;
    int best = 0;
    for (std::size_t i = 0; i < marks.size(); ++i) {
        if (marks[i].trackPx <= trackPx) best = static_cast<int>(i);
        else break;
    }
    return best;
}

} // namespace scrollmarks
