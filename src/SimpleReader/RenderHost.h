#pragma once
// RenderHost —— M2 渲染宿主解耦
// 目标：渲染管线（ViewWindow + SimpleContainer + VirtualDoc + TocPanel + ScrollBar，
//       以及 Tooltip / ImageView / Homepage 辅助窗）可由任意 UI 壳创建和驱动，为 wxWidgets 壳铺路。
// 约定：本模块只做搬移收敛——类注册、子窗口创建、布局、打开/导航/排版命令均来自
//       原 MainWindow.cpp 的 WM_CREATE / WM_SIZE / WM_EPUB_OPEN / WM_EPUB_PARSED /
//       WM_LOAD_ERROR / WM_EPUB_CACHE_UPDATED / WM_COMMAND 既有实现，逻辑不变。

#ifdef _WIN32
#define NOMINMAX
#include <Windows.h>
#else
// E9：Linux/macOS 下本头保持可编译（命令面 + 标签 API 为跨平台契约；
// Commands.cpp 等可移植 TU 引用）。窗口/消息入口的类型用占位替身——
// 实现体仅存在于 Windows TU，Linux 侧链接时不会取用这些符号。
using HWND = void*;
struct RECT { long left, top, right, bottom; };
using WPARAM = unsigned long long;
using LPARAM = unsigned long long;
using ULONG_PTR = unsigned long long;
#endif
#include <string>
#include <vector>
#include <cstdint>

// ================= 生命周期 =================

// 创建渲染宿主：内部完成渲染层类注册、子窗口创建、AppBootstrap 装配与首次布局。
//   parent : 宿主父窗口，渲染子窗口全部直接挂在其下
//   rc     : 父窗口客户区矩形（首次布局范围）
// 返回渲染主窗口句柄（g_hView）；重复调用幂等返回既有句柄，失败返回 nullptr。
// 注意：g_hInst 需已初始化（Win32 入口在 wWinMain 赋值；wx 壳用 GetModuleHandleW(nullptr) 同值）。
HWND create_render_host(HWND parent, RECT rc);

// 布局：按父客户区矩形重排 TOC / 阅读区 / 滚动条 / 主页（原 WM_SIZE 布局体搬移）。
// 状态栏（g_hStatus）若存在一并显隐；壳层没有状态栏时该段自动跳过。
void resize_render_host(RECT rcParentClient);

// 销毁渲染宿主：停渲染定时器、flush 阅读记录、销毁渲染子窗口并释放管线对象。
// 与原 WM_DESTROY 的收尾行为一致；销毁后可再次 create_render_host 重建。
void destroy_render_host();

// ================= 最小命令面（收敛自现有 WM_COMMAND / WM_EPUB_OPEN 实际用法） =================

// 打开书籍：等价原 WM_EPUB_OPEN（BookFactory 创建 + 后台解析，完成后经
// WM_EPUB_PARSED / WM_LOAD_ERROR 通知 g_hWnd）。返回 true 表示解析已启动。
bool open_book_path(const std::wstring& path);

// 跳转到第 spine_id 个 spine 块（0 基）：与目录点击同一跳转路径（"#page=N" 约定）。
void goto_spine(int spine_id);

// 重新排版当前书：等价 ID_EPUB_RELOAD（仅书籍已加载时生效）。
void reload();

// 字号增减（delta>0 放大 / delta<0 缩小，钳制与 ID_FONT_BIGGER/SMALLER 一致）与复位。
void font_size_step(float delta);
void font_size_reset();

// 行高增减与复位（ID_LINE_HEIGHT_UP/DOWN/RESET 同款钳制）。
void line_height_step(float delta);
void line_height_reset();

// 文档宽度增减与复位（ID_WIDTH_BIGGER/SMALLER/RESET 同款钳制）。
void doc_width_step(float delta);
void doc_width_reset();

// 缩放增减与复位（ID_ZOOM_BIGGER/SMALLER/RESET 同款钳制）。
void zoom_step(float delta);
void zoom_reset();

// 书籍是否已加载（g_states.isLoaded 只读入口）。
bool is_book_loaded();

// ================= S-1 阶段 2：多标签文档实例化 API =================

// 从持久化会话路径集合重建 TabManager 实例集合（每个标签独立 Book + VirtualDoc）。
void tabs_rebuild(const std::vector<std::wstring>& paths);

// 仅为该路径创建文档实例（不加载），返回索引；-1=格式不支持/超上限。
int  tabs_add_instance(const std::wstring& path);

// 激活指定标签实例：已加载则瞬时切换（<100ms，无重载）；未加载则按需解析。
bool tabs_switch(int idx);

// 关闭并释放指定标签实例（其 worker 在 VirtualDoc 析构中有界 join）。
void tabs_close(int idx);

// 查路径对应实例索引；-1 表示无。
int  tabs_find_path(const std::wstring& path);

// 最近一次标签切换耗时（微秒），供自动化计时验证。
long long tabs_last_switch_us();

// ================= 异步完成回调（壳层消息转发入口） =================

// 后台解析以消息通知 g_hWnd：WM_EPUB_PARSED / WM_LOAD_ERROR / WM_EPUB_CACHE_UPDATED。
// 任意壳收到后原样转调以下三个函数即可驱动渲染层（Win32 旧入口已在 WndProc 内转调）。
void on_book_parsed(std::uint64_t generation);  // B1：加载生成号 uint64（旧路径：消息 WPARAM）
void on_book_load_error(WPARAM wp, LPARAM lp);  // lp 为 CoTaskMemFree 堆串，函数内部释放
void on_cache_updated(WPARAM wp, LPARAM lp);    // V-1：wp=标志位（EPUB_CACHE_F_*），lp=delta 的 float 位模式
void flush_pending_open();                      // batch32 D2：补开解析忙时暂存的开书请求（完成点自动调用）
