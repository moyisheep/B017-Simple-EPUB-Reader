// ShortcutHelp.cpp — F15 快捷键帮助汇总实现（见 ShortcutHelp.height）。
#include "ShortcutHelp.h"

namespace shortcut_help {

std::vector<Row> build(const std::vector<Entry>& entries,
                       const std::map<std::string, std::string>& overrides)
{
    std::vector<Row> rows;
    rows.reserve(entries.size());
    for (const Entry& e : entries) {
        Row r;
        r.labelKey = e.labelKey;
        const auto it = overrides.find(e.key);
        if (it != overrides.end()) {
            r.customized = true;
            if (it->second.empty()) {
                r.gesture.clear();
                r.disabled = true;
            } else {
                r.gesture = it->second;
            }
        } else {
            r.gesture = e.def;
        }
        rows.push_back(std::move(r));
    }
    return rows;
}

} // namespace shortcut_help
