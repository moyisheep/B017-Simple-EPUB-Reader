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
// 指针重载（batch14）：零拷贝版本，供整册大文件（TXT/HTML）检测路径使用，
// 语义与 string 版完全一致（data 为 nullptr 或 len 为 0 → 空结果）。
std::u16string utf8_to_utf16(const std::string& utf8);
std::string     utf16_to_utf8(const std::u16string& utf16);
std::u16string utf8_to_utf16(const char* data, size_t len);
std::string     utf16_to_utf8(const char16_t* data, size_t len);

// ---------- 代码页降级解码（batch14，Book 层 ACP 回退的等价物） ----------
// ACP（Windows 系统 ANSI 代码页）→ UTF-8：
//   Windows = MultiByteToWideChar(CP_ACP, 0)（非法字节→系统替换符，不失败）；
//   Linux   = locale 字符集（nl_langinfo(CODESET)）经 iconv，转不动时逐字节
//             Latin-1 兜底（0x80-0xFF → U+0080-U+00FF），永不失败、字节可逆。
// 说明：Linux 无 ACP 概念，取 locale 字符集为最贴近的系统默认编码；与 Windows
// 非 CJK 区域下 ACP 回退得到乱码的行为同级（详见 batch14 报告「语义对齐」节）。
std::string acp_to_utf8(const char* data, size_t len);

// 指定 Windows 代码页 ID → UTF-8（CHM charset 表：936/950/932/949/1251/1252…）：
//   Windows = MultiByteToWideChar(codepage, 0)；
//   Linux   = 代码页 → iconv 名（GBK/BIG5/SHIFT_JIS/EUC-KR/CP1251/CP1252）。
// codepage 0 = ACP（同上）；65001 = UTF-8 原样透传；未知代码页/转码失败 =
// 原字节透传（调用方按「转不动 = 原样」处理，与既有 CHM ansi_to_utf8 语义一致）。
std::string codepage_to_utf8(int codepage, const char* data, size_t len);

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
