#pragma once

// ============================================================================
// 命令面板中性目录模型（A1-2 / D8 命令面板）。
//
// 聚合壳层菜单命令（IDM_PORT_*）与语义命令（cmds::Cmd 映射表）为统一目录项：
//   id           稳定动作标识（壳层/语义两层前缀，供派发与测试断言）
//   labelKey     显示名 Lang 文案键（双语经既有 Lang 范式解析）
//   categoryKey  分类 Lang 文案键
//   shortcut     默认快捷键文本（可空；配置覆盖由壳层按加速器表回填）
//   executable   可执行标识（目录项当前均为可执行；预留禁用项口径）
//   kind/shellId/cmd  派发回指：壳层菜单 ID 或语义命令枚举
//
// 可移植性：本头/实现仅依赖标准库 + Commands.height（中性命令枚举）；不引用 wx /
// Win32 / 平台头。查询为 ASCII 大小写不敏感子串匹配，空查询返回全表，结果
// 保持目录原序（稳定排序）。
// ============================================================================

#include <string>
#include <vector>

#include "Commands.h"

namespace palette {

enum class Kind { Shell, Cmd };

struct Entry {
    std::string id;
    std::string labelKey;
    std::string categoryKey;
    std::string shortcut;
    bool        executable = true;
    Kind        kind = Kind::Shell;
    int         shellId = -1;          // Kind::Shell：壳层菜单 ID；其余 -1
    cmds::Cmd   cmd = cmds::Cmd::NightMode;  // Kind::Cmd：语义命令；Shell 忽略
    std::string match;                  // 中性 ASCII 检索串（标识 + 英文别名）
};

// 全量目录（壳层 13 + 语义命令 26；顺序即菜单/映射表原序）。
const std::vector<Entry>& all();

// ASCII 大小写不敏感子串匹配；空查询返回全表；结果保持目录原序（稳定）。
std::vector<Entry> query(const std::string& text);

std::size_t shell_count();   // 壳层命令条数
std::size_t cmd_count();     // 语义命令条数

} // namespace palette
