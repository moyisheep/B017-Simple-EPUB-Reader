// FileAssoc.h — F12：文件关联的应用内机制（只读状态查询 + 一键脚本生成）。
//
// 硬约束：本模块与应用 UI 一律不写注册表（系统级改动需用户显式执行）。
// 应用内仅：
//   1) query() 只读查询 HKCU\Software\Classes\<ext> 的默认 ProgID 与打开命令；
//   2) build_ps1()/build_reg() 生成供用户自行运行的注册脚本（HKCU，免管理员）。
// 实际注册动作登记为挂起项，由用户执行脚本完成（见 docs/features-peripheral-2026-11-30.md）。
#pragma once

#include <string>
#include <vector>

namespace file_assoc {

struct AssocStatus {
    bool registered = false;   // 该扩展名当前是否已有 ProgID 关联
    std::string progId;        // HKCU\Software\Classes\<ext> 默认值
    std::string command;       // ProgID\shell\open\command 默认值
};

// 默认关联扩展名（与打开对话框白名单一致）。
std::vector<std::string> default_extensions();

// 只读查询单个扩展名（如 ".epub"）。非 Windows 或读取失败返回 registered=false。
AssocStatus query(const std::string& ext);

// 生成 PowerShell 注册脚本内容（HKCU，免管理员；用户右键“使用 PowerShell 运行”）。
// exePath 为 SimpleReader.exe 绝对路径；exts 为含点扩展名列表。
std::string build_ps1(const std::string& exePath, const std::vector<std::string>& exts);

// 生成 .reg 注册表脚本内容（HKCU；用户双击导入）。
std::string build_reg(const std::string& exePath, const std::vector<std::string>& exts);

} // namespace file_assoc
