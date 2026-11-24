#pragma once


#include <string>
#include <atomic>
#include <bit>
#include <vector>
#include <memory>
#include <future>
#include <unordered_map>
#include <cstdint>

#include "NotifyPayload.h"

#ifdef _WIN32
#define NOMINMAX
#include <Windows.h>
#include <CommCtrl.h>
#include <mmsystem.h>
#include <d2d1.h>
#else
// E9/B1 中性替身：实现体仅存在于 Windows TU，Linux 壳不解析这些符号；
// 类型仅用于头文件声明自洽，与 RenderHost.h 同口径（同名同类型别名重复声明合法）。
using HWND = void*;
using HINSTANCE = void*;
using HIMAGELIST = void*;
using MMRESULT = unsigned long;
using WPARAM = unsigned long long;
using LPARAM = unsigned long long;
using UINT = unsigned int;
using UINT_PTR = unsigned long long;
using ULONG_PTR = unsigned long long;
using LRESULT = long long;
struct POINT { long x; long y; };
struct RECT { long left, top, right, bottom; };
#endif

// B1 中性坐标结构（替代 D2D1_RECT_F 进入段落/载荷结构；Windows 投递层可按需回包）。
struct RectF { float left = 0.f, top = 0.f, right = 0.f, bottom = 0.f; };
struct PointI { int x = 0, y = 0; };

#ifdef _WIN32
// ============================================================================
// Windows 投递层消息族与位编码（B2/B4 由 notify::Event 中性枚举接管；
// WPARAM/LPARAM 位编码仅保留在本层，跨平台契约面读取 notify::Payload）。
// ============================================================================
constexpr UINT WM_EPUB_PARSED = WM_APP + 1;
constexpr UINT WM_EPUB_UPDATE_SCROLLBAR = WM_APP + 2;

constexpr UINT WM_EPUB_CACHE_UPDATED = WM_APP + 4;
constexpr UINT WM_EPUB_ANCHOR = WM_APP + 5;

// V-1：WM_EPUB_CACHE_UPDATED 参数编码——标志位随消息走（原先放在 worker 侧
// 原子标志，UI 滞后消费预取任务的排队消息时会误 exchange 掉标志，真正的
// 重排/锚点消息到达时滚动恢复丢失）。
//   WPARAM = 标志位；LPARAM = delta 的 float 位模式（低 32 位，位精确，
//   旧 static_cast<LPARAM>(float) 截断小数且语义不明）。
constexpr WPARAM EPUB_CACHE_F_RELOAD = 0x1;   // 本次更新为重排完成：按 m_percent 恢复滚动
constexpr WPARAM EPUB_CACHE_F_ANCHOR = 0x2;   // 本次更新需按 m_anchor_id 锚点定位

// S-1 阶段 2：WPARAM 高 16 位编入 VirtualDoc ownerTag，UI 侧过滤非激活实例的
// 后台装配消息（各标签 worker 独立运行，避免后台标签的文档集污染激活视图）。
constexpr WPARAM EPUB_CACHE_OWNER_SHIFT = 16;
constexpr WPARAM EPUB_CACHE_FLAG_MASK = 0xFFFF;
inline WPARAM vd_pack_cache_msg(int ownerTag, WPARAM flags)
{
    return ((static_cast<WPARAM>(ownerTag & 0xFFFF) & EPUB_CACHE_FLAG_MASK) << EPUB_CACHE_OWNER_SHIFT)
        | (flags & EPUB_CACHE_FLAG_MASK);
}
inline int vd_cache_owner(WPARAM wp)
{
    return static_cast<int>((wp >> EPUB_CACHE_OWNER_SHIFT) & EPUB_CACHE_FLAG_MASK);
}

inline LPARAM vd_encode_cache_delta(float v)
{
    return static_cast<LPARAM>(
        static_cast<unsigned long>(std::bit_cast<unsigned int>(v)));
}

inline float vd_decode_cache_delta(LPARAM lp)
{
    const auto bits = static_cast<unsigned int>(
        static_cast<unsigned long long>(lp) & 0xFFFFFFFFull);
    return std::bit_cast<float>(bits);
}
constexpr UINT WM_EPUB_TOOLTIP = WM_APP + 6;
constexpr UINT WM_EPUB_NAVIGATE = WM_APP + 7;
constexpr UINT TB_SETBUTTONTEXT(WM_USER + 8);
constexpr UINT WM_LOAD_ERROR(WM_USER + 9);
constexpr UINT WM_USER_SCROLL(WM_USER + 10);
constexpr UINT SBM_SETSPINECOUNT(WM_USER + 11);
constexpr UINT SBM_SETPOSITION(WM_USER + 12);
constexpr UINT WM_EPUB_OPEN(WM_USER + 13);
#endif // _WIN32


// 设置为0时不显示
// B2（#21 残留收口）：状态栏窗格 ID 为中性 int（SetStatus 入参即 int），不再用 Win32 UINT。
constexpr int STATUSBAR_INFO = 1;
constexpr int STATUSBAR_SPINE_INFO = 2;
constexpr int STATUSBAR_OFFSET_INFO = 3;
constexpr int STATUSBAR_TOTAL_TIME = 4;
constexpr int STATUSBAR_FONT_NAME = 5;
constexpr int STATUSBAR_FONT_SIZE = 6;
constexpr int STATUSBAR_LINE_HEIGHT = 7;
constexpr int STATUSBAR_DOC_WIDTH = 8;
constexpr int STATUSBAR_DOC_ZOOM = 9;
constexpr int STATUSBAR_FRAME_RATE = 10;
constexpr int STATUSBAR_HOVER_TEXT = 11;
constexpr int STATUSBAR_HOVER_FONT = 12;
// F2.4：当前文件格式（BookFactory 类型分派的等价查询，azw3 显示 KF8；
// Book/ 目录禁改，分派表在 Tools.cpp status_format_text() 复刻）
constexpr int STATUSBAR_FORMAT = 13;

// F2.4：状态栏信息位清单（12 类逐项显隐）。ini_key 为 [statusbar] 段键名
// （值 0/1，无记录=显示，默认全 1 = 现集合）；lang_key 为菜单/偏好设置的词条。
// STATUSBAR_HOVER_FONT（12）为历史遗留未使用窗格，不参与显隐清单。
struct StatusItemDef
{
    int            pane;      // SetStatus 窗格 id（g_statusBuf key）
    const wchar_t* ini_key;   // INI [statusbar] 键名
    const char*    lang_key;  // 界面文案词条
    const wchar_t* label_fb;  // 词条缺失时的兜底文案
};
inline constexpr StatusItemDef kStatusItems[] = {
    { STATUSBAR_INFO,        L"info",        "status.item.info",        L"提示信息" },
    { STATUSBAR_SPINE_INFO,  L"progress",    "status.item.progress",    L"总进度" },
    { STATUSBAR_OFFSET_INFO, L"current",     "status.item.current",     L"当前进度" },
    { STATUSBAR_TOTAL_TIME,  L"time",        "status.item.time",        L"阅读时长" },
    { STATUSBAR_FONT_NAME,   L"font_name",   "status.item.font_name",   L"字体名" },
    { STATUSBAR_FONT_SIZE,   L"font_size",   "status.item.font_size",   L"字号" },
    { STATUSBAR_LINE_HEIGHT, L"line_height", "status.item.line_height", L"行距" },
    { STATUSBAR_DOC_WIDTH,   L"doc_width",   "status.item.doc_width",   L"文档宽" },
    { STATUSBAR_DOC_ZOOM,    L"zoom",        "status.item.zoom",        L"缩放" },
    { STATUSBAR_FORMAT,      L"format",      "status.item.format",      L"文件格式" },
    { STATUSBAR_FRAME_RATE,  L"frame_rate",  "status.item.frame_rate",  L"帧率" },
    { STATUSBAR_HOVER_TEXT,  L"hover_text",  "status.item.hover_text",  L"悬停预览" },
};
inline constexpr int kStatusItemCount =
    static_cast<int>(sizeof(kStatusItems) / sizeof(kStatusItems[0]));

// 按窗格 id 取 [statusbar] 键名；不在清单内（如 STATUSBAR_HOVER_FONT）返回 nullptr
inline const wchar_t* status_item_key(int pane)
{
    for (const auto& it : kStatusItems)
        if (it.pane == pane) return it.ini_key;
    return nullptr;
}

// F2.4：状态栏项显隐切换命令（右键菜单/偏好设置共用；+ 索引 0..kStatusItemCount-1）
constexpr int IDM_STATUS_ITEM_BASE = 40110;   // 40110-40121，避开 40060-40106 已用段

// S-1 阶段 1：多标签标签栏命令（wx_shell.cpp 分派；避开 40110-40121 状态栏项段）
constexpr int IDM_TAB_NEXT        = 40122;   // Ctrl+Tab
constexpr int IDM_TAB_PREV        = 40123;   // Ctrl+Shift+Tab
constexpr int IDM_TAB_CLOSE       = 40124;   // Ctrl+W / 标签关闭按钮 / 右键菜单
constexpr int IDM_TAB_CLOSE_OTHERS = 40125;   // 右键菜单
constexpr int IDM_TAB_CLOSE_RIGHT = 40126;   // 右键菜单
constexpr int IDM_TAB_COPY_PATH   = 40127;   // 右键菜单
constexpr int IDM_TAB_TEST_OPEN    = 40128;   // 自动化：读 <SR_SETTINGS_DIR>/sr_test_open.txt 开书
constexpr int IDM_TAB_TEST_SWITCH = 40129;   // 自动化：读 sr_test_switch.txt 索引 → 计时切换
constexpr int IDM_TAB_TEST_SNAPSHOT = 40130; // 自动化：把各标签位置/查找/书签快照写盘供独立性断言
constexpr int kMaxTabs            = 8;       // 标签上限（超出拒绝 + 状态栏提示）

// F2.4：按显隐开关强制重建状态栏（Tools.cpp 实现；勾选变化/偏好确定后调用，
// 隐藏项立即消失，无需等下一次 SetStatus）
void statusbar_refresh();


const wchar_t MAIN_CLASS[] = L"SimpleEPUBReader";
const wchar_t IMAGEVIEW_CLASS[] = L"Imageview";
const wchar_t HOMEPAGE_CLASS[] = L"HomepageClass";
const wchar_t VIEW_CLASS[] = L"ViewClass";
const wchar_t SCROLLBAR_CLASS[] = L"ScrollBarEx";
const wchar_t TOC_CLASS[] = L"TocPanelClass";
const wchar_t TOOLTIP_CLASS[] = L"TooltipClass";

// 可随时改（B8：改 extern，原 static 每 TU 一份副本致帧率恒 0）
// B2（#21 残留收口）：帧率计数器中性 int，不再用 Win32 UINT。
extern int g_frame_count;

struct ScrollPosition
{
    int spine_id = 0;
    float offset = 0.0f;
    float height = 0.0f;
};



struct BodyBlock {
    int spine_id = 0;
    int block_id = 0;
    std::string html;
    float height = 0.0f; // 未渲染前默认 -1

};

struct HtmlBlock {
    int spine_id;
    float height = 0.0f;
    std::string head;
    std::vector<BodyBlock> body_blocks;
};




enum class ImgFmt { PNG, JPEG, BMP, GIF, TIFF, SVG, UNKNOWN };


struct ImageFrame
{
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride = 0;          // 每行字节数
    std::vector<uint8_t> rgba;     // 连续像素，8-bit * 4
    std::vector<uint8_t> raw_data;     // 连续像素，8-bit * 4
};



struct FontItem
{
    std::wstring familyName;   // 字体原名（en-us）
    std::wstring displayName;  // 中文名（zh-cn），没有就用 familyName
};

// 一个字符在窗口坐标系中的包围盒（B1：RectF 替代 D2D1_RECT_F，跨平台中立）
struct CharBox
{
    wchar_t  ch;
    RectF rect;   // 左上角 (x,y) 右下角 (x+width,y+height)
    std::wstring familyName;
    size_t   offset; // 在整篇纯文本中的偏移
};

// 一行文本的所有字符
using LineBoxes = std::vector<CharBox>;


class SimpleContainer;
class VirtualDoc;
class Book;
struct AppStates;
struct AppSettings;
class TocPanel;
class ScrollBarEx;
class AppBootstrap;
class ReadingRecorder;

extern HWND  g_hToc;    // 侧边栏 TreeView
extern HIMAGELIST g_hImg ;   // 图标(可选)
extern HWND      g_hWnd ;
extern HWND g_hStatus ;   // 状态栏句柄
extern HWND g_hView ;
extern HWND g_hTooltip ;
extern HWND g_hImageview ;
extern HWND g_hViewScroll ;
extern HWND g_hHomepage ;

extern HINSTANCE g_hInst;
extern std::shared_ptr<SimpleContainer> g_cMain;
extern std::shared_ptr<SimpleContainer> g_cTooltip;
extern std::shared_ptr<SimpleContainer> g_cImage;
extern std::shared_ptr<SimpleContainer> g_cHome;

extern std::shared_ptr<Book>  g_book;

extern std::future<void> g_parse_task;

// S-1 阶段 2：g_vd 为“激活指针”非拥有别名——真实所有权归 TabManager 的 TabDoc::vd。
// 每个标签持有独立 VirtualDoc（自带 worker）；切换时 reassign 到目标实例。
extern VirtualDoc* g_vd;

extern  std::atomic<float> g_offsetY;

extern std::wstring g_find_pending;   // 搜索跳转后待选中的查询（页面加载完成时消费）

extern AppStates g_states;
extern AppSettings g_cfg;

extern std::unique_ptr<AppBootstrap> g_bootstrap;
extern std::unique_ptr<ReadingRecorder> g_recorder;

// 定时器句柄：B4 对齐 plat::start_precise_timer 的 uintptr_t 口径（中性，不再用
// Win32 MMRESULT）。tick/flush/update 一次性定时器经 plat 层注册；scroll/framerate
// 为壳侧 wxTimer 在役守卫（值 0/1，非真实句柄）。
extern  std::uintptr_t g_tickTimer;   // 0 表示当前没有定时器
extern  std::uintptr_t g_flushTimer;

extern  std::uintptr_t g_updateTimer;

extern  std::uintptr_t g_scrollTimer;
extern  std::uintptr_t g_framerateTimer ;
extern std::atomic<float> g_velocity;     // 像素/秒

extern int g_center_offset;

extern std::string g_globalCSS ;

extern  int   g_splitX ;       // 当前 TOC 宽度（初始值）
extern  bool  g_dragging ;     // 是否正在拖动
extern  bool  g_imageview_dragging;
extern  PointI g_imageview_drag_pos;
extern  bool g_mouse_tracked ;

extern  int g_imageviewRenderW ;

extern std::unique_ptr<TocPanel> g_toc;
extern std::unique_ptr<ScrollBarEx> g_scrollbar;
extern std::unordered_map<int, std::wstring> g_statusBuf;

// B3（#19/#31）壳侧中性槽：core/渲染层不直连 wx/Win32 菜单、状态栏与定时器，
// 由 MainFrame 启动时注册实现；未注册时空转。定时器 kind：0=滚动动画，1=帧率。
// 线程模型归一与投递层切换随 B4 收口。
#include <functional>
extern std::function<void()> g_menu_sync_sink;
extern std::function<void(const std::wstring& text)> g_status_text_sink;
extern std::function<void(int kind, bool on)> g_timer_sink;
