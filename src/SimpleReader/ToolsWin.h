#pragma once

// E2 拆分：Win32 平台件声明（实现单元 tools_win.cpp，仅 Windows 壳编译）。
// 可移植纯算法见 Tools.h（tools_text.cpp，三平台共用）。
// 消费规则：用到下列任一函数的 TU 显式 include 本头；只用纯算法的 TU
// （含 Linux 侧）include Tools.h 即可，不拖入 Windows 头。

#define NOMINMAX
#include <Windows.h>
#include <ShlObj.h>
#include <dwrite.h>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;

#include "Constants.h"
#include "resource.h"
#include "Tools.h"   // 纯算法声明一并可用（原 Tools.h 消费面语义不变）

// ---------- 编码 / 路径（Windows 实现；core 侧请用 plat:: / Book/TextUtil.h） ----------
std::string w2a(const std::wstring& s);
std::wstring a2w(const std::string& s);
fs::path exe_dir();
fs::path documents_dir();

// ---------- CSS / HTML 注入（依赖 exe_dir / g_cfg） ----------
std::string get_global_css();
void inject_global_css(std::string& html);
void inject_css(std::string& html);

// ---------- 菜单 / 状态栏（HWND 专属） ----------
void CheckAllMenuItem();
void SetStatus(int pane, const wchar_t* msg);
void statusbar_refresh();
std::wstring OpenEpubWithDialog(HWND hwnd);

// ---------- 渲染联动（g_cMain/g_vd/g_hView 壳层全局） ----------
void UpdateCache(void);
void convert_coordinate(POINT& pt);
bool IsMouseOverWindow(HWND hWnd);

// ---------- 文件 / 临时目录 ----------
bool SaveHDCAsBmp(HDC hdc, int width, int height, const wchar_t* name);
void LogToFile(const std::string& message);
std::string make_temp_dir();
void clear_temp_fonts();
wchar_t* DupPath(const wchar_t* src);

// ---------- 定时器回调（B4：注册层走中性 plat::start_precise_timer；下方
// CALLBACK 签名为遗留 mm 回调体，供 plat 静态 trampoline 调用） ----------
void OnFrameRateTimer(UINT, UINT, DWORD_PTR, DWORD_PTR, DWORD_PTR);
void OnScrollTimer(UINT, UINT, DWORD_PTR, DWORD_PTR, DWORD_PTR);
void OnFlush(UINT, UINT, DWORD_PTR, DWORD_PTR, DWORD_PTR);
void Tick(UINT, UINT, DWORD_PTR, DWORD_PTR, DWORD_PTR);
void OnUpdateTimer(UINT, UINT, DWORD_PTR, DWORD_PTR, DWORD_PTR);

// B4：阅读记录 tick 一次性定时器注册（plat 中性句柄 g_tickTimer）。
void schedule_tick_timer();

// ---------- 诊断输出（OutputDebugString 通道） ----------
void DumpBookRecord();
void DumpHex(const wchar_t* tag, const std::wstring& s);
void DbgPrint(const char* fmt, ...);
void EnableClearType();

// ---------- HTML 预处理（依赖 g_book/g_cMain/g_cImage/g_cTooltip 壳层全局） ----------
void replace_svg_with_img(std::string& html, const fs::path& tempDir);
void replace_math_with_svg(std::string& html);
void PreprocessHTML(std::string& html);
void preprocess_js(std::string& html);

// ---------- DWrite 字体名（IDWriteTextLayout/TextFormat） ----------
std::wstring GetMainFontNameFromTextLayout(ComPtr<IDWriteTextLayout> pTextLayout);
std::string GetFontNameFromTextFormat(ComPtr<IDWriteTextFormat> textFormat);
