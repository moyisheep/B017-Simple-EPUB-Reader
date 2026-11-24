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
#include <cstdio>
#include <filesystem>
#include <map>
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

// ---------- wstring 边界（Book::load(std::wstring) 旧接口遗留；core 内部一律 UTF-8 窄串） ----------
// 宽字符串 ↔ UTF-8：Windows wchar_t=UTF-16，Linux wchar_t=UTF-32，平台后端各自译码。
std::string     wstring_to_utf8(const std::wstring& w);
std::wstring    utf8_to_wstring(const std::string& utf8);

// ---------- 文件系统 / 句柄边界（UTF-8 窄串入参，平台后端转原生宽/窄形式） ----------
// UTF-8 路径 → 原生 fs::path（Win=宽路径构造，规避窄构造按 ANSI 解释；POSIX=字节透传）。
std::filesystem::path fs_path_from_utf8(const std::string& utf8);
// 以 UTF-8 路径打开文件（mode 为 ASCII，如 "rb"/"wb"）；失败返回 nullptr。
FILE* fopen_utf8(const std::string& path, const char* mode);
// 64 位偏移定位（Win: _fseeki64/_ftelli64；POSIX: LP64 fseek/ftell）。
int      fseek64(FILE* f, long long offset, int origin);
long long ftell64(FILE* f);

// ---------- 环境变量 ----------
std::string get_env(const char* name);                 // 未设置/空 → 空串
void        set_env(const char* name, const char* value);  // value=nullptr/空 → 清除

// ---------- 配置目录（UTF-8，尾部分隔符） ----------
// SR_SETTINGS_DIR 覆盖；否则 Win=%APPDATA%/SimpleReader，
// Linux=$XDG_CONFIG_HOME/SimpleReader 或 ~/.config/SimpleReader。
std::string config_dir();

// ---------- 调试输出（Win: OutputDebugStringA；Linux: stderr） ----------
void debug_output(const char* msg);

// ---------- 系统 UI 语言是否为中文 ----------
bool system_lang_is_zh();

// ---------- 线程安全 localtime（Win: localtime_s；POSIX: localtime_r） ----------
std::tm* localtime_port(const std::time_t* t, std::tm* out);

// ---------- 旧 INI 迁移中性快照（platform 后端填充；AppSettings 映射落 TOML） ----------
struct LegacyIni {
    bool present = false;
    int  night_mode = 0, page_mode = 0, ui_lang = 0, page_preset = 0;
    bool comic_rtl = false, comic_fit_width = true;
    bool enableCSS = true, enableJS = false, enableEPUBFonts = true,
         enableGlobalCSS = true, enableScrollAnimation = false,
         enableHoverPreview = true, enableClickPreview = true,
         enableCustomFont = false, enableFontRealtimePreview = true,
         displayTOC = true, displayStatusBar = true, displayMenuBar = true,
         displayScrollBar = true, displayToolbar = true, displayFrameRate = true;
    int   font_size = 16;
    float line_height = 1.5f;
    int   document_width = 600;
    int   page_w_mm = 210, page_h_mm = 297, page_margin_mm = 20, tooltip_width = 500;
    std::string font_name;
    std::string background;
    int   win_x = -1, win_y = -1, win_w = -1, win_h = -1;
    bool  win_maximized = false;
    int   autoscroll_px = 0;
    int   paragraph_spacing_px = 0;
    float first_line_indent_em = 0.0f;
    bool  text_align_justify = false;
    bool  body_font_override = false;
    bool  body_font_family_override = false;
    int   theme_id = -1;
    std::map<std::string, int> statusbar;
};
// 读取旧 settings.ini：Windows 走 profile 引擎（含重复段合并去重）；
// Linux 无旧 INI 场景，返回 false（present=false）。
bool read_legacy_ini(const std::string& path_utf8, LegacyIni& out);

// ---------- 精确定时器（替代 timeSetEvent；回调在独立线程触发） ----------
using TimerCallback = void (*)(void* ctx);
uintptr_t start_precise_timer(int interval_ms, bool periodic, TimerCallback cb, void* ctx);
void      stop_precise_timer(uintptr_t id);

// ---------- 渲染线程 → UI 线程通知（替代 PostMessage(g_hWnd, ...)） ----------
// native_window：Windows=HWND；Linux 阶段由壳层注入队列/事件源。
void post_to_ui(void* native_window, std::uint32_t msg, std::uintptr_t wp, std::uintptr_t lp);

} // namespace plat
