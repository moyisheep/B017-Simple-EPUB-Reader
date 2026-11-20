// ============================================================
// Platform.h —— 跨平台适配层（E7/E9）
//
// 目标：把散布在 core/shell 的 Win32 专属 API 收敛到本层，core 与
// 渲染抽象只依赖这里的接口。三平台语义统一：
//   - 字符串：core 内部一律 UTF-8 (std::string)；宽字符仅在平台层内部出现
//   - Windows: 宽字符 = UTF-16 (wchar_t 16 位)；Linux: wchar_t 为 32 位，
//     平台实现内部自行处理，**不暴露 wchar_t 接口给 core**
//
// 分阶段接入（见 docs/cross-platform-plan.md 步骤 1）：
//   第一批：UTF 转换（纯标准实现）+ 环境查询
//   第二批：定时器 / UI 线程通知（替代 timeSetEvent / PostMessage）
//   第三批：剪贴板 / 文件对话框
// ============================================================
#pragma once

#include <cstdint>
#include <string>

namespace plat {

// ---------- UTF 转换（纯标准 C++ 实现，platform/utf.cpp，三平台共用） ----------
// 非法字节序列返回空串；合法性与 Windows API 行为对齐由 tests/test_utf.cpp 验证。
std::u16string utf8_to_utf16(const std::string& utf8);
std::string     utf16_to_utf8(const std::u16string& utf16);

// ---------- 环境查询（返回 UTF-8 路径，目录带尾部分隔符） ----------
std::string documents_dir();   // 用户文档目录（Win: SHGetKnownFolderPath）
std::string temp_dir();        // 临时目录（Win: GetTempPath）
std::string exe_dir();         // 可执行文件所在目录
int         dpi_for_system();  // 系统 DPI（96 = 100%）
int         dpi_for_window(void* native_window);  // 平台句柄：Windows=HWND，Linux=nullptr→系统值

// ---------- 精确定时器（替代 timeSetEvent；回调在独立线程触发） ----------
using TimerCallback = void (*)(void* ctx);
uintptr_t start_precise_timer(int interval_ms, bool periodic, TimerCallback cb, void* ctx);
void      stop_precise_timer(uintptr_t id);

// ---------- 渲染线程 → UI 线程通知（替代 PostMessage(g_hWnd, ...)） ----------
// native_window：Windows=HWND；Linux 阶段由壳层注入队列/事件源。
void post_to_ui(void* native_window, std::uint32_t msg, std::uintptr_t wp, std::uintptr_t lp);

} // namespace plat
