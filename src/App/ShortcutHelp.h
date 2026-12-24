// ShortcutHelp.height — F15：快捷键帮助对话框的中性汇总模型。
//
// 从既有 accel::table()（ui/accel_defs.height）与 g_cfg.keys 用户覆盖生成帮助行；
// 不依赖 wx，可无头测试。对话框（dialogs.cpp）负责把 labelKey 经 lang::tr 本地化。
#pragma once

#include <map>
#include <string>
#include <vector>

namespace shortcut_help {

// 帮助行输入：由对话框从 accel::Def 映射，避免本模块反向依赖 ui 头。
struct Entry {
    std::string key;       // [keys] 动作名
    std::string def;       // 默认手势（空 = 默认无快捷键）
    std::string labelKey;  // 文案键
};

struct Row {
    std::string labelKey;
    std::string gesture;   // 生效手势（覆盖优先；空串 = 无快捷键/被禁用）
    bool customized = false; // 是否来自用户覆盖（含显式清空=禁用）
    bool disabled = false;   // 覆盖为空串 → 用户显式禁用
};

// 汇总帮助行：overrides 为 g_cfg.keys（动作名 → 手势串）。
// 规则：
//   - 有非空覆盖：gesture=覆盖值，customized=true；
//   - 覆盖为空串：gesture=""，customized=true，disabled=true（显式禁用）；
//   - 无覆盖：gesture=默认值，customized=false。
std::vector<Row> build(const std::vector<Entry>& entries,
                       const std::map<std::string, std::string>& overrides);

} // namespace shortcut_help
