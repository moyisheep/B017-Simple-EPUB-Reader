// SdlCompatWindow.cpp —— wx 兼容层窗口实现：SDL 顶层窗口生命周期、软件画布绘制
// 管线、子窗口树/命中测试、鼠标键盘/文本输入派发、sizer 布局、内置控件绘制、
// 拆分窗口/页容器、模态对话框、拖放与剪贴板之外的窗口层杂项。
#include "SdlCompatInternal.h"
#include "../Platform.h"   // plat::ui_scale / apply_ui_scale / plat::fopen_utf8（统计文件打开）
#include "../DebugLog.h"   // plat::debug_log（SR_DEBUG 下写 debug.log）
#include "../StatsFormat.h"

#include <SDL3/SDL.h>

#include "SdlCompatSoft.h"

#if defined(_M_X64) || defined(__x86_64__) || defined(_M_IX86)
#include <immintrin.h>
#define SR_WIN_X86_SIMD 1
#endif
#if defined(_MSC_VER)
#include <intrin.h>   // __cpuid/__cpuidex/_xgetbv：AVX2 运行期探测
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <atomic>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dwmapi.h>
#undef DrawText // windows.h 的 DrawText 宏会改写 dc.DrawText 成员调用
#endif

// 本地整数矩形（替代 SkIRect；脏区/裁剪计算用）。
struct SrIRect {
    int fLeft = 0, fTop = 0, fRight = 0, fBottom = 0;
    static SrIRect MakeLTRB(int l, int t, int r, int b) { return SrIRect{l, t, r, b}; }
    void setLTRB(int l, int t, int r, int b) { fLeft = l; fTop = t; fRight = r; fBottom = b; }
    void setEmpty() { fLeft = fTop = fRight = fBottom = 0; }
    void join(const SrIRect& o) {
        if (o.fLeft >= o.fRight || o.fTop >= o.fBottom) return;
        if (fLeft >= fRight || fTop >= fBottom) { *this = o; return; }
        fLeft = std::min(fLeft, o.fLeft); fTop = std::min(fTop, o.fTop);
        fRight = std::max(fRight, o.fRight); fBottom = std::max(fBottom, o.fBottom);
    }
};

// ===========================================================================
// 顶层窗口状态
// ===========================================================================
struct SrTop {
    wxWindow* win = nullptr;
    SDL_Window* sdl = nullptr;
    wxWindow* focus = nullptr; // 该顶层最近一次获得键盘焦点的子窗口
    bool dirty = false;
    // 局部失效：dirtyAll=false 时仅 dirtyRect（逻辑 DIP，顶层客户区坐标）需要重绘
    bool dirtyAll = false;
    SrIRect dirtyRect{0, 0, 0, 0};
    // 直写落屏：阅读画布已把最终 RGB 帧直写 SDL 表面，本帧跳过软件缓冲→SDL 转换。
    bool skipReadback = false;
    SrIRect directRect{0, 0, 0, 0};   // 直写上屏的物理矩形（其余脏区仍需转换）
    bool directValid = false;         // 窗口表面内容 == 上次直写的画布帧（可做行平移直写）
    SrIRect directCanvasRect{0, 0, 0, 0};  // 上次直写覆盖的物理矩形（跨帧保留，供条带平移校验）
    bool maximized = false;
    // 全屏：进入前的窗口化矩形与最大化态，退出时按它原样还原。
    bool softFullscreen = false;      // 真全屏被拒时的回退（去边框 + 最大化）
    bool windowedMaximized = false;
    int windowedX = 0, windowedY = 0, windowedW = 0, windowedH = 0;
    unsigned long long fsGeneration = 0;   // 每次切换自增，尸检日志用它对齐轮次
    double scale = 1.0;
    int surfW = 0, surfH = 0;
    std::unique_ptr<SrSoftCanvas> surface;
    wxAcceleratorTable accel;
    wxMenuBar* menubar = nullptr;
};

// 前向声明：切全屏后要重算顶层逻辑矩形（定义在本文件后段）。全屏路径在 ShowFullScreen
// 里先用到它，没有声明就是 C3861（集成线批 48 就是这么红的）。
static void after_geometry_change(SrTop* t);

static std::vector<SrTop*> g_tops;
static std::vector<wxWindow*> g_deferred_delete;
static wxWindow* g_focus = nullptr;
static wxWindow* g_capture = nullptr;
static wxWindow* g_hover = nullptr;
static wxWindow* g_active = nullptr;
// 弹层菜单在 LEFT_DOWN 上激活并销毁自身后，随后的 LEFT_UP 会落到指针下的
// 底层窗口（阅读区/目录），在 wx 中这次抬起属于菜单，不应触发底层点击。
static bool g_swallow_left_up = false;

// 标题栏深浅色（对应 wxApp::SetAppearance；Light→浅色标题栏）
static int g_titlebar_dark = -1; // -1=未设置（跟随系统）

#if defined(_WIN32)
static void apply_titlebar_sdl(SDL_Window* sdl)
{
    if (g_titlebar_dark < 0 || !sdl) return;
    SDL_PropertiesID props = SDL_GetWindowProperties(sdl);
    HWND hwnd = static_cast<HWND>(
        SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    if (!hwnd) return;
    BOOL dark = g_titlebar_dark ? TRUE : FALSE;
    // Win10 各 build 对 19/20 支持不一：两个属性都设，单属性失败不影响另一个
    DwmSetWindowAttribute(hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof(dark));
    DwmSetWindowAttribute(hwnd, 19, &dark, sizeof(dark));
}

void plat::apply_titlebar_appearance()
{
    for (SrTop* t : g_tops) {
        if (t->sdl) apply_titlebar_sdl(t->sdl);
    }
}

void set_titlebar_dark(bool dark)
{
    g_titlebar_dark = dark ? 1 : 0;
    plat::apply_titlebar_appearance();
}
#else
void plat::apply_titlebar_appearance() {}
void set_titlebar_dark(bool) {}
#endif

struct wxWindow::SrWin {
    bool hidden = false; // wx 语义：子窗口默认可见（顶层窗口由 Show 控制）
    bool enabled = true;
    wxRect rect{0, 0, wxDefaultCoord, wxDefaultCoord};
    wxSize minSize, maxSize;
    bool minSet = false, maxSet = false;
    wxFont font;
    bool fontSet = false;
    wxColour bg, fg;
    bool bgSet = false, fgSet = false;
    int bgStyle = 0;
    wxCursor cursor{wxCURSOR_ARROW};
    wxDropTarget* drop = nullptr;
    bool overlay = false;   // 主窗内浮层（菜单等）：绘制在普通子窗口之上，且不可被直写覆盖
    int cornerRadiusDip = 0; // >0 = 顶层弹层窗四角圆角（DIP），角外像素 alpha 置 0
    int paintDepth = 0;
    SrTop* top = nullptr; // 仅顶层窗口非空
};

// ---------------------------------------------------------------------------
// 存活/顶层辅助
// ---------------------------------------------------------------------------
static bool is_alive(const wxObject* o)
{
    return o && !std::weak_ptr<int>(o->m_alive).expired();
}

static bool is_toplevel_type(const wxWindow* w)
{
    // 弹层（wxPopupWindow）也走子窗口绘制树：菜单是主窗内的浮层，不再各自开
    // 独立 SDL 顶层窗口（否则最小化/置顶/焦点/坐标转换全要单独兜）。
    return w && dynamic_cast<const wxTopLevelWindow*>(w) != nullptr;
}

static SrTop* top_of(wxWindow* w)
{
    for (wxWindow* p = w; p; p = p->parent_) {
        if (p->impl_ && p->impl_->top) return p->impl_->top;
    }
    return nullptr;
}

static void destroy_top_state(wxWindow* w)
{
    if (!w || !w->impl_ || !w->impl_->top) return;
    SrTop* t = w->impl_->top;
    w->impl_->top = nullptr;
    if (t->sdl) {
        SDL_DestroyWindow(t->sdl);
        t->sdl = nullptr;
    }
    auto it = std::find(g_tops.begin(), g_tops.end(), t);
    if (it != g_tops.end()) g_tops.erase(it);
    delete t;
}

static SrTop* ensure_top(wxWindow* w)
{
    if (!w || !w->impl_ || !is_toplevel_type(w)) return nullptr;
    if (w->impl_->top) return w->impl_->top;
    SrTop* t = new SrTop();
    t->win = w;
    w->impl_->top = t;
    // 顶层窗口是事件传播的根：parent 仅表示所有者/归属（如弹层的锚点），
    // 弹层/对话框内未处理的事件不能冒泡到拥有者窗口（否则弹层鼠标移动会
    // 命中菜单栏，触发菜单来回切换/循环弹出）。
    w->m_parent = nullptr;
    g_tops.push_back(t);
    return t;
}

static SrTop* top_by_sdl_id(Uint32 windowID)
{
    if (windowID == 0) return nullptr;
    for (SrTop* t : g_tops) {
        if (t->sdl && SDL_GetWindowID(t->sdl) == windowID) return t;
    }
    return nullptr;
}

static void window_abs_logical(wxWindow* w, SrTop* t, int& ox, int& oy);

// SIMP-38 取证：点击图片 → 查看器 链在平台层的那几跳（命中测试/直写落屏）。
// env SR_IMGCHAIN=<绝对路径> 才写；未设时每次一次 static 判断。
static void imgchain_log(const char* tag, const char* fmt, ...)
{
    static const char* path = std::getenv("SR_IMGCHAIN");
    if (!path || !*path) return;
    FILE* f = std::fopen(path, "a");
    if (!f) return;
    const long long us = static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
    std::fprintf(f, "us=%lld ts=%.3f tag=%s ", us, static_cast<double>(us) / 1000.0, tag);
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(f, fmt, ap);
    va_end(ap);
    std::fputc('\n', f);
    std::fclose(f);
}

// SIMP-38 取证：列出压在某物理矩形上、本帧可见的子窗口（含深层），
// 用来回答「直写只覆盖画布时，还有谁被丢掉了」。
static void collect_visible_in(wxWindow* w, SrTop* t, const SrIRect& rect, std::string& out,
                               wxWindow* skip)
{
    if (!w) return;
    for (wxWindow* c : w->children_) {
        if (!c || !c->impl_ || c->impl_->hidden || is_toplevel_type(c)) continue;
        int cx = 0, cy = 0;
        window_abs_logical(c, t, cx, cy);
        const SrIRect cr = SrIRect::MakeLTRB(cx, cy, cx + c->impl_->rect.width,
                                             cy + c->impl_->rect.height);
        if (c != skip && c->IsShown() && cr.fLeft < rect.fRight && cr.fRight > rect.fLeft &&
            cr.fTop < rect.fBottom && cr.fBottom > rect.fTop) {
            char b[128];
            std::snprintf(b, sizeof(b), "%p@%d,%d %dx%d ov=%d", (void*)c, cx, cy,
                          c->impl_->rect.width, c->impl_->rect.height,
                          c->impl_->overlay ? 1 : 0);
            if (!out.empty()) out += " | ";
            out += b;
        }
        collect_visible_in(c, t, rect, out, skip);
    }
}

static void mark_dirty(wxWindow* w)
{
    if (SrTop* t = top_of(w)) {
        t->dirty = true;
        // 子窗口只累积自身矩形：整窗 dirtyAll 会让每个滚动帧都做全窗合成+全帧转换，
        // 并让画布直写落屏永久不可用。顶层自身/无 impl 时才升级为整窗。
        if (!t->win || w == t->win || !w->impl_) {
            t->dirtyAll = true;
        } else if (!t->dirtyAll) {
            int ox = 0, oy = 0;
            window_abs_logical(w, t, ox, oy);
            const SrIRect r = SrIRect::MakeLTRB(ox, oy, ox + w->impl_->rect.width,
                                                oy + w->impl_->rect.height);
            if (t->dirtyRect.fLeft >= t->dirtyRect.fRight ||
                t->dirtyRect.fTop >= t->dirtyRect.fBottom) {
                t->dirtyRect = r;
            } else {
                t->dirtyRect.fLeft = std::min(t->dirtyRect.fLeft, r.fLeft);
                t->dirtyRect.fTop = std::min(t->dirtyRect.fTop, r.fTop);
                t->dirtyRect.fRight = std::max(t->dirtyRect.fRight, r.fRight);
                t->dirtyRect.fBottom = std::max(t->dirtyRect.fBottom, r.fBottom);
            }
        }
    }
    plat::core_wake();
}

static void mark_top_full(SrTop* t)
{
    if (!t) return;
    t->dirty = true;
    t->dirtyAll = true;
}

// ---------------------------------------------------------------------------
// DPI：SDL 顶层窗口以物理像素创建/呈现；wx 语义（窗口树、逻辑坐标）用 DIP。
// 逻辑 DIP × 显示缩放 = 物理 px。SDl 鼠标/事件坐标是窗口内物理像素偏移，
// 命中测试前须换算为逻辑坐标。
// ---------------------------------------------------------------------------
// 界面缩放覆盖值：0 = 跟随系统。所有「本窗口 DIP ↔ 物理像素」的折算都必须走
// top_scale()/GetContentScaleFactor()，它们先看这个值；跨显示器桌面坐标
// （physical_to_logical 等）仍用系统值，因为那是桌面事实、不是本窗口的假想 DPI。
static double g_ui_scale_override = 0.0;

double plat::ui_scale() { return g_ui_scale_override; }

double plat::ui_scale_factor()
{
    if (g_ui_scale_override > 0.01) return g_ui_scale_override;
    const SDL_DisplayID id = SDL_GetPrimaryDisplay();
    const float s = id ? SDL_GetDisplayContentScale(id) : 0.0f;
    return s > 0.01f ? static_cast<double>(s) : 1.0;
}

void plat::set_ui_scale(double scale)
{
    g_ui_scale_override = scale > 0.01 ? scale : 0.0;
}

static double display_scale_at(int x, int y)
{
    SDL_Point p{x, y};
    SDL_DisplayID id = SDL_GetDisplayForPoint(&p);
    if (id == 0) return 1.0;
    const float s = SDL_GetDisplayContentScale(id);
    return s > 0.01f ? static_cast<double>(s) : 1.0;
}

static double top_scale(const SrTop* t)
{
    if (g_ui_scale_override > 0.01) return g_ui_scale_override;
    if (t && t->sdl) {
        const float s = SDL_GetWindowDisplayScale(t->sdl);
        if (s > 0.01f) return static_cast<double>(s);
        return t->scale > 0 ? t->scale : 1.0;
    }
    return t && t->scale > 0 ? t->scale : 1.0;
}

// wx 的屏幕坐标与布局一致使用逻辑 DIP；SDL 窗口位置/全局鼠标/显示器边界在
// Windows 高 DPI 下是物理像素，两者必须显式换算，否则 ClientToScreen、
// wxGetMousePosition、弹层/提示框定位在缩放显示器上会偏移。
wxPoint plat::physical_to_logical(const wxPoint& pp)
{
    const double s = display_scale_at(pp.x, pp.y);
    return wxPoint(static_cast<int>(std::lround(pp.x / s)),
                   static_cast<int>(std::lround(pp.y / s)));
}

wxPoint plat::logical_to_physical(const wxPoint& lp)
{
    int count = 0;
    SDL_DisplayID* ids = SDL_GetDisplays(&count);
    double primaryScale = 1.0;
    if (ids && count > 0) {
        SDL_DisplayID pid = SDL_GetPrimaryDisplay();
        const float ps = pid ? SDL_GetDisplayContentScale(pid) : 0.0f;
        if (ps > 0.01f) primaryScale = static_cast<double>(ps);
        for (int i = 0; i < count; ++i) {
            SDL_Rect b{};
            if (!SDL_GetDisplayBounds(ids[i], &b)) continue;
            float ds = SDL_GetDisplayContentScale(ids[i]);
            if (ds <= 0.01f) ds = 1.0f;
            const double lx0 = b.x / ds, ly0 = b.y / ds;
            const double lx1 = (b.x + b.w) / ds, ly1 = (b.y + b.h) / ds;
            if (lp.x >= lx0 && lp.x < lx1 && lp.y >= ly0 && lp.y < ly1) {
                wxPoint out(static_cast<int>(std::lround(lp.x * ds)),
                            static_cast<int>(std::lround(lp.y * ds)));
                SDL_free(ids);
                return out;
            }
        }
    }
    if (ids) SDL_free(ids);
    return wxPoint(static_cast<int>(std::lround(lp.x * primaryScale)),
                   static_cast<int>(std::lround(lp.y * primaryScale)));
}

// 输入法候选窗跟随插入点：SDL 默认把候选窗贴在窗口左上角，中文输入时既遮挡正文
// 又与光标脱节。把光标矩形（控件客户区逻辑坐标）换算成顶层窗口内物理像素后下发。
void plat::update_ime_caret(wxWindow* w, int caretX, int caretClientY, int caretH)
{
    SrTop* t = top_of(w);
    if (!t || !t->sdl || !w || !w->impl_) return;
    int winX = 0, winY = 0;
    SDL_GetWindowPosition(t->sdl, &winX, &winY);
    const wxPoint screenLogical = w->ClientToScreen(wxPoint(caretX, caretClientY));
    const wxPoint phys = plat::logical_to_physical(screenLogical);
    SDL_Rect r{};
    r.x = phys.x - winX;
    r.y = phys.y - winY;
    r.w = 1;
    r.h = std::max(1, static_cast<int>(std::lround(caretH * top_scale(t))));
    SDL_SetTextInputArea(t->sdl, &r, 0);
    // SR_TRACE=ime：把逻辑光标 → 物理候选窗矩形的换算结果打出来，用于 DPI 口径核对
    // （无输入法的无头环境里，这是唯一能验证「候选窗钉在插入符处」的证据）。
    if (const char* tr = std::getenv("SR_TRACE")) {
        if (std::string(tr) == "ime") {
            std::fprintf(stderr,
                         "[ime] scale=%.3f client=(%d,%d) screen=(%d,%d) win=(%d,%d) "
                         "area=(%d,%d,%d,%d)\n",
                         top_scale(t), caretX, caretClientY, phys.x, phys.y, winX, winY, r.x,
                         r.y, r.w, r.h);
            std::fflush(stderr);
        }
    }
}

void wxWindow::SyncImeCaret(int x, int y, int h) { plat::update_ime_caret(this, x, y, h); }

static void apply_cursor(wxWindow* w)
{
    if (!w) return;
    SrTop* t = top_of(w);
    if (!t || !t->sdl) return;
    static SDL_Cursor* cache[8] = {};
    SDL_SystemCursor sys = SDL_SYSTEM_CURSOR_DEFAULT;
    switch (w->impl_->cursor.type_) {
        case wxCURSOR_HAND: sys = SDL_SYSTEM_CURSOR_POINTER; break;
        case wxCURSOR_IBEAM: sys = SDL_SYSTEM_CURSOR_TEXT; break;
        case wxCURSOR_SIZEWE: sys = SDL_SYSTEM_CURSOR_EW_RESIZE; break;
        case wxCURSOR_SIZENS: sys = SDL_SYSTEM_CURSOR_NS_RESIZE; break;
        default: sys = SDL_SYSTEM_CURSOR_DEFAULT; break;
    }
    int idx = 0;
    switch (sys) {
        case SDL_SYSTEM_CURSOR_POINTER: idx = 1; break;
        case SDL_SYSTEM_CURSOR_TEXT: idx = 2; break;
        case SDL_SYSTEM_CURSOR_EW_RESIZE: idx = 3; break;
        case SDL_SYSTEM_CURSOR_NS_RESIZE: idx = 4; break;
        default: idx = 0; break;
    }
    if (!cache[idx]) cache[idx] = SDL_CreateSystemCursor(sys);
    if (cache[idx]) SDL_SetCursor(cache[idx]);
}

// ===========================================================================
// 绘制上下文 / 绘制管线
// ===========================================================================
static SrPaintCtx g_paint_ctx;
// 当前顶层绘制允许的局部区域（逻辑 DIP，顶层客户区坐标）。仅 paint_toplevel 设置。
static SrIRect g_paint_dirty{0, 0, 0, 0};
static double g_paint_event_ms = 0.0;   // SR_PAINT_TRACE：paint_one 内 ProcessEvent 累计

SrPaintCtx* plat::current_paint_ctx() { return &g_paint_ctx; }

wxDC* plat::current_paint_dc() { return nullptr; }

static const wxColour& bg_of(const wxWindow* w)
{
    static const wxColour kDefault(240, 240, 240);
    return (w->impl_ && w->impl_->bgSet) ? w->impl_->bg : kDefault;
}

// 递归绘制窗口树（canvas 已按 scale 缩放；坐标为窗口相对逻辑坐标）
static void paint_tree(wxWindow* w, SrSoftCanvas* canvas, double scale, int ax, int ay,
                       int tx, int ty);

// ax/ay：窗口在顶层客户区的绝对逻辑坐标（用于裁剪/命中/上下文）；
// tx/ty：相对父窗口客户区的平移量（父级 canvas 已平移到父窗口原点，不可重复加绝对坐标）。
// 本帧实际参与绘制的子窗节点数：paint_toplevel 每帧清零，paint_one 通过脏区裁剪后自增。
static int g_paint_nodes = 0;
// 本帧背景填充耗时（µs）：paint_toplevel 每帧清零，paint_one 累加（顶层那一份单列到 bg）。
static double g_paint_fill_us = 0.0;
static double g_paint_root_fill_us = 0.0;
static wxWindow* g_paint_root = nullptr;   // 本帧的顶层窗口（paint_one 用来区分 bg/fill）
static bool g_bgTrace = false;   // SR_PAINT_BGFILL_TRACE：整窗重绘帧打印节点矩形与填充判定

// ---- 背景填充要不要做：「不透明覆盖」判据（SR_PAINT_BGFILL=always 可切回旧行为）----
// 一个节点的背景填充，只有在「它的子树并不保证铺满自己」时才有意义。正文画布是
// wxBG_STYLE_PAINT 自绘窗，根面板 / splitter / canvasWrap 都被它盖住，滚动帧却各填
// 一次全幅底色 —— 实测每帧约 2.6 ms 花在「填一块马上被盖掉的灰」上。
// smart 模式跳过着色，但节点照常参与脏区裁剪与遍历（裁剪在前，不影响重绘范围）。
static const bool g_bgfillSmart = [] {
    const char* v = std::getenv("SR_PAINT_BGFILL");
    return !(v && (std::strcmp(v, "always") == 0 || std::strcmp(v, "0") == 0));
}();

// 子窗并集是否盖满本节点矩形：逐块扣减，扣空即「被完全覆盖」。
// 只把「自身也铺满」的子窗算作覆盖面（递归判定），隐藏/顶层/零尺寸子窗不算。
static bool children_cover_rect(wxWindow* w, int depth);

// 该窗口子树是否保证铺满自身整个矩形（= 父节点可以省掉这一块的背景填充）。
static bool subtree_fills_own_rect(wxWindow* w, int depth)
{
    if (!w || !w->impl_ || w->impl_->hidden) return false;
    const wxRect& r = w->impl_->rect;
    if (r.width <= 0 || r.height <= 0) return false;
    if (w->impl_->bgSet && bg_of(w).Alpha() >= 255) return true;   // 显式不透明底色
    if (w->impl_->bgStyle == wxBG_STYLE_PAINT) return true;        // 自绘契约：处理器铺满整幅
    if (depth <= 0) return false;
    return children_cover_rect(w, depth);
}

static bool children_cover_rect(wxWindow* w, int depth)
{
    const wxRect& r = w->impl_->rect;
    SrIRect remain[24];
    int remainCount = 0;
    remain[remainCount++].setLTRB(0, 0, r.width, r.height);
    for (wxWindow* c : w->children_) {
        if (!c || !c->impl_ || c->impl_->hidden || is_toplevel_type(c)) continue;
        const wxRect& cr = c->impl_->rect;
        if (cr.width <= 0 || cr.height <= 0) continue;
        if (!subtree_fills_own_rect(c, depth - 1)) continue;
        for (int i = 0; i < remainCount;) {
            const SrIRect cur = remain[i];
            if (cr.x >= cur.fRight || cr.x + cr.width <= cur.fLeft ||
                cr.y >= cur.fBottom || cr.y + cr.height <= cur.fTop) {
                ++i;
                continue;
            }
            remain[i] = remain[--remainCount];   // 摘掉当前块，再把它裂成至多 4 块放回
            auto push = [&](int l, int t, int rr, int b) {
                if (rr <= l || b <= t || remainCount >= 24) return;
                remain[remainCount++].setLTRB(l, t, rr, b);
            };
            push(cur.fLeft, cur.fTop, std::min<int>(cur.fRight, cr.x), cur.fBottom);
            push(std::max<int>(cur.fLeft, cr.x + cr.width), cur.fTop, cur.fRight, cur.fBottom);
            const int mx0 = std::max<int>(cur.fLeft, cr.x);
            const int mx1 = std::min<int>(cur.fRight, cr.x + cr.width);
            push(mx0, cur.fTop, mx1, std::min<int>(cur.fBottom, cr.y));
            push(mx0, std::max<int>(cur.fTop, cr.y + cr.height), mx1, cur.fBottom);
        }
        if (remainCount == 0) return true;
    }
    return remainCount == 0;
}

// 只填「本节点该填、却没有不透明子窗覆盖」的设备像素块（相对本节点客户区）。
// 必须在设备像素空间算：逻辑坐标下完全覆盖的一对父子，在 125% 等分数缩放下会差 1 个
// 设备像素（父按 clipRect 的 floor/ceil 外扩，子按 fillRect 的 lround 取整），
// 那个缝由父节点负责，逻辑空间扣减看不见它，跳过填充就会留下上一帧的残影。
// 取整一律往「多填」的方向偏：父矩形外扩、子矩形收紧——多填无害（子窗随后覆盖），
// 少填就是可见残影。块数超上限时保守处理为整块填充。
static void fill_uncovered_blocks(wxWindow* w, SrSoftCanvas* canvas, double scale, int ax, int ay,
                                  int wpx, int hpx, SrRGBA colour, int depth)
{
    const double s = scale > 0 ? scale : 1.0;
    const double originX = ax * s;
    const double originY = ay * s;
    SrIRect remain[24];
    int remainCount = 0;
    // 本节点自己的范围按 clipRect 的取整（floor/ceil，向外扩）——
    // 与旧行为「整块 drawPaint」实际覆盖的像素完全一致。
    remain[remainCount++].setLTRB(static_cast<int>(std::floor(originX)),
                                  static_cast<int>(std::floor(originY)),
                                  static_cast<int>(std::ceil((ax + wpx) * s)),
                                  static_cast<int>(std::ceil((ay + hpx) * s)));
    bool overflow = false;
    for (wxWindow* c : w->children_) {
        if (!c || !c->impl_ || c->impl_->hidden || is_toplevel_type(c)) continue;
        const wxRect& cr = c->impl_->rect;
        if (cr.width <= 0 || cr.height <= 0) continue;
        if (!subtree_fills_own_rect(c, depth - 1)) continue;
        const int cx0 = static_cast<int>(std::lround((ax + cr.x) * s));
        const int cy0 = static_cast<int>(std::lround((ay + cr.y) * s));
        const int cx1 = static_cast<int>(std::lround((ax + cr.x + cr.width) * s));
        const int cy1 = static_cast<int>(std::lround((ay + cr.y + cr.height) * s));
        for (int i = 0; i < remainCount;) {
            const SrIRect cur = remain[i];
            if (cx0 >= cur.fRight || cx1 <= cur.fLeft || cy0 >= cur.fBottom || cy1 <= cur.fTop) {
                ++i;
                continue;
            }
            remain[i] = remain[--remainCount];
            auto push = [&](int l, int t, int rr, int b) {
                if (rr <= l || b <= t) return;
                if (remainCount >= 24) { overflow = true; return; }
                remain[remainCount++].setLTRB(l, t, rr, b);
            };
            push(cur.fLeft, cur.fTop, std::min<int>(cur.fRight, cx0), cur.fBottom);
            push(std::max<int>(cur.fLeft, cx1), cur.fTop, cur.fRight, cur.fBottom);
            const int mx0 = std::max<int>(cur.fLeft, cx0);
            const int mx1 = std::min<int>(cur.fRight, cx1);
            push(mx0, cur.fTop, mx1, std::min<int>(cur.fBottom, cy0));
            push(mx0, std::max<int>(cur.fTop, cy1), mx1, cur.fBottom);
        }
        if (remainCount == 0) return;   // 已被完全覆盖：本节点不需要填
    }
    if (overflow) {   // 块太碎：退回整块填充（等价旧行为）
        canvas->drawPaint(colour);
        return;
    }
    for (int i = 0; i < remainCount; ++i) {
        const SrIRect& b = remain[i];
        if (g_bgTrace) {
            std::fprintf(stderr, "[bg] %p lbl=%s abs=%d,%d %dx%d fill=%d,%d-%d,%d\n",
                         (void*)w, w->GetLabel().ToStdString().c_str(), ax, ay, wpx, hpx,
                         b.fLeft, b.fTop, b.fRight, b.fBottom);
            std::fflush(stderr);
        }
        // 设备块 → 本节点逻辑坐标：用精确原点（不是四舍五入后的整数），
        // 这样 fillRect 的 lround(mapX) 能落回同一批设备像素。
        canvas->fillRect((b.fLeft - originX) / s, (b.fTop - originY) / s,
                         (b.fRight - b.fLeft) / s, (b.fBottom - b.fTop) / s, colour);
    }
}

static void paint_one(wxWindow* w, SrSoftCanvas* canvas, double scale, int ax, int ay,
                      int tx, int ty)
{
    if (!is_alive(w) || !w->impl_ || w->impl_->hidden) return;
    const wxRect& r = w->impl_->rect;
    const int wpx = r.width < 0 ? 0 : r.width;
    const int hpx = r.height < 0 ? 0 : r.height;
    if (wpx <= 0 || hpx <= 0) return;
    if (ax + wpx <= g_paint_dirty.fLeft || ax >= g_paint_dirty.fRight ||
        ay + hpx <= g_paint_dirty.fTop || ay >= g_paint_dirty.fBottom)
        return;

    ++g_paint_nodes;   // 本帧实际参与绘制的节点数（walk 的规模口径）
    canvas->save();
    canvas->translate(tx, ty);
    canvas->clipRect(0, 0, wpx, hpx);

    // 背景：显式设置用显式色；PAINT 风格不填（自绘铺满）；其余填默认灰。
    // smart 模式只填「没有被不透明子窗覆盖」的部分（见 fill_uncovered_blocks）；
    // SR_PAINT_BGFILL=always 退回整块填充的旧行为。
    const bool fillWanted = w->impl_->bgSet || w->impl_->bgStyle != wxBG_STYLE_PAINT;
    if (fillWanted) {
        const SrRGBA colour = w->impl_->bgSet
            ? SrRGBA{bg_of(w).Red(), bg_of(w).Green(), bg_of(w).Blue(), bg_of(w).Alpha()}
            : SrRGBA{240, 240, 240, 255};
        const auto fillT0 = std::chrono::steady_clock::now();
        if (g_bgfillSmart) {
            fill_uncovered_blocks(w, canvas, scale, ax, ay, wpx, hpx, colour, 4);
        } else {
            canvas->drawPaint(colour);
        }
        const double fillUs = std::chrono::duration<double, std::micro>(
            std::chrono::steady_clock::now() - fillT0).count();
        g_paint_fill_us += fillUs;
        if (w == g_paint_root) g_paint_root_fill_us += fillUs;
    }

    std::weak_ptr<int> alive = w->m_alive;
    g_paint_ctx.canvas = canvas;
    g_paint_ctx.scale = scale > 0 ? scale : 1.0;
    g_paint_ctx.originX = ax;
    g_paint_ctx.originY = ay;
    g_paint_ctx.window = w;
    w->impl_->paintDepth++;
    wxPaintEvent ev(w->GetId());
    ev.SetEventObject(w);
    const auto evT0 = std::chrono::steady_clock::now();
    w->ProcessEvent(ev);
    const double evMs = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - evT0).count();
    g_paint_event_ms += evMs;
    if (std::getenv("SR_PAINT_TRACE") && evMs > 2.0) {
        std::fprintf(stderr, "[pw] win=%p name=%s %dx%d ev=%.1f\n",
            (void*)w, w->GetName().ToStdString().c_str(), wpx, hpx, evMs);
        std::fflush(stderr);
    }
    if (alive.expired()) {
        // 处理器里销毁了本窗口：impl_ 已释放，不能再写 paintDepth。
        canvas->restore();
        return;
    }
    w->impl_->paintDepth--;

    // 子窗可能在各自的 PAINT 里销毁兄弟窗口：遍历快照，销毁者由 is_alive 兜住。
    const std::vector<wxWindow*> kids = w->children_;
    for (wxWindow* c : kids) {
        if (!c || !c->impl_ || c->impl_->hidden) continue;
        // 顶层窗（对话框/设置/统计等）有自己的 SDL 窗口；若仍作为父窗的子节点
        // 参与绘制，会把自身内容按屏幕坐标“重影”画进父窗口正文，并造成重绘卡顿。
        if (is_toplevel_type(c)) continue;
        paint_tree(c, canvas, scale, ax + c->impl_->rect.x, ay + c->impl_->rect.y,
                   c->impl_->rect.x, c->impl_->rect.y);
    }
    g_paint_ctx.canvas = nullptr;
    g_paint_ctx.window = nullptr;
    canvas->restore();
}

static void paint_tree(wxWindow* w, SrSoftCanvas* canvas, double scale, int ax, int ay,
                       int tx, int ty)
{
    paint_one(w, canvas, scale, ax, ay, tx, ty);
}

static bool toplevel_shown(SrTop* t)
{
    return t->sdl && (SDL_GetWindowFlags(t->sdl) & SDL_WINDOW_HIDDEN) == 0;
}

// ---- 直写落屏（阅读画布快速通道）----
// 常规落屏：displayFrame→DrawBitmap 进软件画布→SDL_ConvertPixels→SDL 表面，多遍全帧拷贝。
// 阅读画布已有最终 RGB 帧，直写 SDL 表面跳过软件画布往返。
static void window_abs_logical(wxWindow* w, SrTop* t, int& ox, int& oy)
{
    ox = 0; oy = 0;
    for (wxWindow* q = w; q && q != t->win; q = q->parent_) {
        if (!q->impl_) break;
        ox += q->impl_->rect.x; oy += q->impl_->rect.y;
    }
}

// SIMP-38：绘制顺序（与 paint_one 同序：本窗先画、再画子树，兄弟按 children_ 正序）
// 里排在 canvas **之后**、可见、且与 canvas 矩形相交的窗口，其像素会被这一帧的直写
// 丢掉（直写只覆盖画布那一片，skipReadback 又只转换画布以外的脏区）。查看器覆盖层
// 就是这种情况：它是 canvasWrap 的第二层子窗、并非 overlay 标志，旧判据（只看顶层
// 第一层子窗的 overlay）因此放行 → 点图后查看器永远上不了屏。
static bool painted_after_overlap(wxWindow* w, SrTop* t, wxWindow* canvas, const SrIRect& cr,
                                  bool& seen)
{
    for (wxWindow* c : w->children_) {
        if (!c || !c->impl_ || c->impl_->hidden || is_toplevel_type(c)) continue;
        if (c == canvas) {
            seen = true;   // 画布自身的子树属于画布内容，直写会整片替换，不算覆盖层
            continue;
        }
        if (seen && c->IsShown()) {
            int cx = 0, cy = 0;
            window_abs_logical(c, t, cx, cy);
            if (cx < cr.fRight && cx + c->impl_->rect.width > cr.fLeft &&
                cy < cr.fBottom && cy + c->impl_->rect.height > cr.fTop)
                return true;
        }
        if (painted_after_overlap(c, t, canvas, cr, seen)) return true;
    }
    return false;
}

bool plat::direct_present_eligible(wxWindow* w)
{
    if (std::getenv("SR_NO_DIRECT_PRESENT")) return false;   // 调试开关
    // 有可见浮层压在本窗口上时禁用直写：直写只改画布那一片像素，只重绘画布时会把
    // 浮层从窗口表面擦掉（菜单悬停/滚动刷新即如此，表现为「鼠标一动菜单消失」）。
    if (SrTop* tt = top_of(w)) {
        if (tt->win && w->impl_) {
            int ox, oy;
            window_abs_logical(w, tt, ox, oy);
            const SrIRect wr = SrIRect::MakeLTRB(ox, oy, ox + w->impl_->rect.width,
                                                 oy + w->impl_->rect.height);
            for (wxWindow* c : tt->win->children_) {
                if (!c || !c->impl_ || !c->impl_->overlay || c->impl_->hidden) continue;
                int cx, cy;
                window_abs_logical(c, tt, cx, cy);
                const SrIRect cr = SrIRect::MakeLTRB(cx, cy, cx + c->impl_->rect.width,
                                                     cy + c->impl_->rect.height);
                if (cr.fLeft < wr.fRight && cr.fRight > wr.fLeft &&
                    cr.fTop < wr.fBottom && cr.fBottom > wr.fTop)
                    return false;
            }
            // 任意深度：只要画布之后还有可见窗口压在画布上（查看器覆盖层等），就不直写。
            bool seen = false;
            if (painted_after_overlap(tt->win, tt, w, wr, seen)) {
                imgchain_log("direct_block", "w=%p reason=late-child-overlap", (void*)w);
                return false;
            }
        }
    }
    SrTop* t = top_of(w);
    if (!t || !t->dirty || t->dirtyAll || !w || !w->impl_) return false;
    int ox, oy; window_abs_logical(w, t, ox, oy);
    const SrIRect wr = SrIRect::MakeLTRB(ox, oy, ox + w->impl_->rect.width, oy + w->impl_->rect.height);
    const SrIRect& d = t->dirtyRect;
    // 必须整幅脏：条带/单元缓存的落屏只把脏区那一片从缓存拷进工作帧，脏区之外仍是
    // 上一帧内容；直写是整幅写屏，脏区不完整会把旧内容写回窗口（页面文字重影）。
    const bool ok = d.fLeft <= wr.fLeft && d.fTop <= wr.fTop &&
                    d.fRight >= wr.fRight && d.fBottom >= wr.fBottom;
    imgchain_log("direct_eligible", "w=%p ok=%d dirty=%d,%d-%d,%d wrect=%d,%d-%d,%d",
                 (void*)w, ok ? 1 : 0, d.fLeft, d.fTop, d.fRight, d.fBottom, wr.fLeft, wr.fTop,
                 wr.fRight, wr.fBottom);
    return ok;
}


// RGBA32（软件画布缓冲，内存序 R,G,B,A）/ RGB24 → 窗口表面：SDL_ConvertPixels 通用路径
// 慢（1260x893 实测 4.6–9.5ms/帧，是平滑滚动的主要瓶颈），常见 32 位表面按掩码判序后
// 走 SSSE3 通道展开/交换。转换主体抽成 sr_*_to_x32，落屏与回归测试共用一份实现。
void plat::rgba32_to_x32(const unsigned char* src, int w, int h, int srcStride,
                      unsigned char* dst, int dstStride, bool bgra, bool keepAlpha)
{
    if (!src || !dst || w <= 0 || h <= 0) return;
    if (!bgra && keepAlpha) {
        for (int y = 0; y < h; ++y)
            std::memcpy(dst + static_cast<std::size_t>(y) * dstStride,
                        src + static_cast<std::size_t>(y) * srcStride,
                        static_cast<std::size_t>(w) * 4);
        return;
    }
    for (int y = 0; y < h; ++y) {
        const unsigned char* s = src + static_cast<std::size_t>(y) * srcStride;
        unsigned char* d = dst + static_cast<std::size_t>(y) * dstStride;
        int x = 0;
#if SR_WIN_X86_SIMD
        if (bgra) {
            const __m128i sw = _mm_setr_epi8(2, 1, 0, 3, 6, 5, 4, 7, 10, 9, 8, 11, 14, 13, 12, 15);
            const __m128i fill = _mm_set1_epi32(static_cast<int>(keepAlpha ? 0x00000000u : 0xFF000000u));
            for (; x + 4 <= w; x += 4, s += 16, d += 16) {
                __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s));
                v = _mm_shuffle_epi8(v, sw);
                if (!keepAlpha) v = _mm_or_si128(v, fill);
                _mm_storeu_si128(reinterpret_cast<__m128i*>(d), v);
            }
        }
#endif
        for (; x < w; ++x, s += 4, d += 4) {
            if (bgra) { d[0] = s[2]; d[1] = s[1]; d[2] = s[0]; }
            else      { d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; }
            d[3] = keepAlpha ? s[3] : 0xFF;
        }
    }
}

namespace {
// 标量参考实现：SIMD 对拍与回退共用，逐字节结果必须与 SIMD 完全一致。
void rgb24_to_x32_scalar_impl(const unsigned char* src, int w, int h, int srcStride,
                              unsigned char* dst, int dstStride, bool bgra)
{
    for (int y = 0; y < h; ++y) {
        const unsigned char* s = src + static_cast<std::size_t>(y) * srcStride;
        unsigned char* d = dst + static_cast<std::size_t>(y) * dstStride;
        for (int x = 0; x < w; ++x, s += 3, d += 4) {
            const unsigned char r = s[0], g = s[1], b = s[2];
            if (bgra) { d[0] = b; d[1] = g; d[2] = r; }
            else      { d[0] = r; d[1] = g; d[2] = b; }
            d[3] = 0xFF;
        }
    }
}

// 运行期开关：SR_NO_SIMD=1 强制标量，便于排查「SIMD 与标量不一致」这类问题。
bool x32_simd_enabled()
{
    static const bool disabled = std::getenv("SR_NO_SIMD") != nullptr;
    return !disabled;
}
} // namespace

bool plat::cpu_supports_avx2()
{
    static const bool supported = []() -> bool {
#if defined(_MSC_VER)
        int r[4] = {0, 0, 0, 0};
        __cpuid(r, 0);
        if (r[0] < 7) return false;
        __cpuid(r, 1);
        const bool osxsave = (r[2] & (1 << 27)) != 0;
        const bool avx = (r[2] & (1 << 28)) != 0;
        if (!osxsave || !avx) return false;
        // XCR0 的 bit1/bit2 = SSE/YMM 状态已由操作系统保存，否则 AVX 指令会崩。
        const unsigned long long xcr0 = _xgetbv(0);
        if ((xcr0 & 0x6) != 0x6) return false;
        __cpuidex(r, 7, 0);
        return (r[1] & (1 << 5)) != 0;
#elif defined(__GNUC__) || defined(__clang__)
        return __builtin_cpu_supports("avx2");
#else
        return false;
#endif
    }();
    return supported;
}

bool plat::rgb24_x32_avx2_active()
{
#if SR_RGB_AVX2
    return plat::cpu_supports_avx2();
#else
    return false;
#endif
}

void plat::rgb24_to_x32_scalar(const unsigned char* src, int w, int h, int srcStride,
                               unsigned char* dst, int dstStride, bool bgra)
{
    if (!src || !dst || w <= 0 || h <= 0) return;
    rgb24_to_x32_scalar_impl(src, w, h, srcStride, dst, dstStride, bgra);
}

void plat::rgb24_to_x32_simd(const unsigned char* src, int w, int h, int srcStride,
                             unsigned char* dst, int dstStride, bool bgra)
{
    if (!src || !dst || w <= 0 || h <= 0) return;
#if SR_RGB_AVX2
    // AVX2 实现单独编译单元（本 TU 仍是 SSE2 基线）：仅在 CPU 支持时进入。
    if (plat::cpu_supports_avx2()) {
        plat::rgb24_to_x32_avx2(src, w, h, srcStride, dst, dstStride, bgra);
        return;
    }
#endif
    for (int y = 0; y < h; ++y) {
        const unsigned char* s = src + static_cast<std::size_t>(y) * srcStride;
        unsigned char* d = dst + static_cast<std::size_t>(y) * dstStride;
        int x = 0;
#if SR_WIN_X86_SIMD
        const __m128i sh128 = bgra
            ? _mm_setr_epi8(2, 1, 0, -128, 5, 4, 3, -128, 8, 7, 6, -128, 11, 10, 9, -128)
            : _mm_setr_epi8(0, 1, 2, -128, 3, 4, 5, -128, 6, 7, 8, -128, 9, 10, 11, -128);
        const __m128i fill128 = _mm_set1_epi32(static_cast<int>(0xFF000000u));
        // 一次 16 字节装载只消耗 12 字节源数据：必须留出 ≥6 像素余量，否则最后一组
        // 会读到行尾之外（末行即缓冲之外，属于堆越界读）。
        for (; x + 6 <= w; x += 4, s += 12, d += 16) {
            const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s));
            __m128i o = _mm_shuffle_epi8(v, sh128);
            o = _mm_or_si128(o, fill128);
            _mm_storeu_si128(reinterpret_cast<__m128i*>(d), o);
        }
#endif
        for (; x < w; ++x, s += 3, d += 4) {
            const unsigned char r = s[0], g = s[1], b = s[2];
            if (bgra) { d[0] = b; d[1] = g; d[2] = r; }
            else      { d[0] = r; d[1] = g; d[2] = b; }
            d[3] = 0xFF;
        }
    }
}

void plat::rgb24_to_x32(const unsigned char* src, int w, int h, int srcStride,
                     unsigned char* dst, int dstStride, bool bgra)
{
    if (!src || !dst || w <= 0 || h <= 0) return;
    if (!x32_simd_enabled()) {
        rgb24_to_x32_scalar_impl(src, w, h, srcStride, dst, dstStride, bgra);
        return;
    }
    plat::rgb24_to_x32_simd(src, w, h, srcStride, dst, dstStride, bgra);
}

namespace {
// 32 位表面的内存字节序：Rmask 在低 8 位 → 首字节是 R；在 16 位 → 首字节是 B。
struct SrSurfaceOrder {
    bool fast = false;   // 命中已知 32 位排列，可走手写展开
    bool bgra = false;
    bool keepAlpha = false;
};
SrSurfaceOrder surface_order32(SDL_Surface* ws, const SDL_PixelFormatDetails* fd)
{
    SrSurfaceOrder o;
    if (!ws || !fd || SDL_BYTESPERPIXEL(ws->format) != 4) return o;
    const bool rgbx = (fd->Rmask == 0x000000FFu && fd->Gmask == 0x0000FF00u &&
                       fd->Bmask == 0x00FF0000u);
    const bool bgrx = (fd->Rmask == 0x00FF0000u && fd->Gmask == 0x0000FF00u &&
                       fd->Bmask == 0x000000FFu);
    if (!rgbx && !bgrx) return o;
    o.fast = true;
    o.bgra = bgrx;
    o.keepAlpha = (fd->Amask == 0xFF000000u);
    return o;
}

bool convert_rgba32_to_surface(const unsigned char* src, int w, int h, int srcStride,
                                  unsigned char* dst, int dstStride, SDL_Surface* ws,
                                  const SDL_PixelFormatDetails* fd)
{
    if (!src || !dst || !ws || w <= 0 || h <= 0) return false;
    const SrSurfaceOrder o = surface_order32(ws, fd);
    if (o.fast) {
        plat::rgba32_to_x32(src, w, h, srcStride, dst, dstStride, o.bgra, o.keepAlpha);
        return true;
    }
    return SDL_ConvertPixels(w, h, SDL_PIXELFORMAT_RGBA32, src, srcStride, ws->format, dst, dstStride);
}

bool convert_rgb24_to_surface(const unsigned char* src, int w, int h, int srcStride,
                                 unsigned char* dst, int dstStride, SDL_Surface* ws,
                                 const SDL_PixelFormatDetails* fd)
{
    if (!src || !dst || !ws || w <= 0 || h <= 0) return false;
    const SrSurfaceOrder o = surface_order32(ws, fd);
    if (o.fast) {
        plat::rgb24_to_x32(src, w, h, srcStride, dst, dstStride, o.bgra);
        return true;
    }
    if (SDL_BYTESPERPIXEL(ws->format) == 3) {
        for (int y = 0; y < h; ++y)
            std::memcpy(dst + static_cast<std::size_t>(y) * dstStride,
                        src + static_cast<std::size_t>(y) * srcStride, static_cast<std::size_t>(w) * 3);
        return true;
    }
    return SDL_ConvertPixels(w, h, SDL_PIXELFORMAT_RGB24, src, srcStride, ws->format, dst, dstStride);
}
} // namespace

bool plat::direct_present_rgb(wxWindow* w, const unsigned char* rgb, int wpx, int hpx)
{
    SrTop* t = top_of(w);
    if (!t || !t->sdl || !rgb || wpx <= 0 || hpx <= 0) return false;
    int ox, oy; window_abs_logical(w, t, ox, oy);
    const int px = static_cast<int>(std::lround(ox * t->scale));
    const int py = static_cast<int>(std::lround(oy * t->scale));
    SDL_Surface* ws = SDL_GetWindowSurface(t->sdl);
    if (!ws) return false;
    if (px < 0 || py < 0 || px >= ws->w || py >= ws->h) return false;
    // 画布帧可能宽于窗口可见区（布局坐标含被裁剪部分）：只直写可见交集。
    const int cw = std::min(wpx, ws->w - px);
    const int ch = std::min(hpx, ws->h - py);
    if (cw <= 0 || ch <= 0) return false;
    const int bpp = SDL_BYTESPERPIXEL(ws->format);
    const auto pt0 = std::chrono::steady_clock::now();
    // Must lock surface before accessing pixels
    if (!SDL_LockSurface(ws)) return false;   // SDL3：bool，true=成功
    const auto pt1 = std::chrono::steady_clock::now();
    unsigned char* dst = static_cast<unsigned char*>(ws->pixels) +
                         static_cast<size_t>(py) * ws->pitch + static_cast<size_t>(px) * bpp;
    bool ok = convert_rgb24_to_surface(rgb, cw, ch, wpx * 3, dst, ws->pitch, ws,
                                          SDL_GetPixelFormatDetails(ws->format));
    SDL_UnlockSurface(ws);
    if (!ok) return false;
    const auto pt2 = std::chrono::steady_clock::now();
    SDL_Rect r{px, py, cw, ch};
    if (!std::getenv("SR_NO_PRESENT")) SDL_UpdateWindowSurfaceRects(t->sdl, &r, 1);
    const auto pt3 = std::chrono::steady_clock::now();
    {
        auto ms = [](auto a, auto b) {
            return std::chrono::duration<double, std::milli>(b - a).count();
        };
        plat::last_direct_lock_ms = ms(pt0, pt1);
        plat::last_direct_conv_ms = ms(pt1, pt2);
        plat::last_direct_upd_ms = ms(pt2, pt3);
        if (std::getenv("SR_DEBUG")) {
            char tb[192];
            std::snprintf(tb, sizeof(tb), "[dp] lock=%.2f conv=%.2f upd=%.2f %dx%d\n",
                          plat::last_direct_lock_ms, plat::last_direct_conv_ms,
                          plat::last_direct_upd_ms, cw, ch);
            plat::debug_log(tb);
        }
    }
    t->directRect = SrIRect::MakeLTRB(px, py, px + cw, py + ch);
    t->directCanvasRect = t->directRect;
    t->directValid = true;
    plat::last_present_done_ms = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    return true;
}

void plat::direct_present_commit(wxWindow* w)
{
    if (SrTop* t = top_of(w)) t->skipReadback = true;
}

double plat::last_present_done_ms = 0.0;

void plat::present_sync_now(wxWindow* w)
{
    static const bool syncOn = std::getenv("SR_PRESENT_SYNC") != nullptr;
    if (!syncOn || std::getenv("SR_NO_PRESENT_SYNC")) return;
    SrTop* t = top_of(w);
    if (!t || !t->sdl) return;
    SDL_SyncWindow(t->sdl);   // 阻塞到窗口内容真正呈现（SDL 3.2+）
    plat::last_present_done_ms =
        std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
}

// 弹层（wxPopupWindow）是独立顶层窗：不设 owner 时它会脱离主窗口独立存在——
// 主窗最小化/隐藏后菜单仍浮在桌面最上层。用 SDL 的 window parent（SDL 3.2+）指定
// 主窗为 owner：Windows 映射到 owner HWND、X11/Wayland 映射到 transient-for，
// 三平台同一实现，不再直调 Win32。
static void own_popup(SDL_Window* popup, wxWindow* anchor)
{
    if (!popup || !anchor) return;
    SrTop* owner_top = top_of(anchor);
    if (!owner_top || !owner_top->sdl || owner_top->sdl == popup) return;
    SDL_SetWindowParent(popup, owner_top->sdl);
}

double plat::last_toplevel_ms = 0.0;
void wxWindow::SetIcons(const wxIconBundle& icons)
{
    // 未实现（窗口图标）：SDL 在 Windows 上默认使用可执行文件内嵌图标，用户看到的
    // 是对的；本兼容层没有 .ico 解码，改了反而可能把正确图标覆盖成空白。这里留一次
    // 痕迹，避免「看起来有、其实没做」。
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true))
        plat::debug_log("[wx] SetIcons() 未实现（沿用 exe 内嵌图标），icons=" +
                        std::to_string(icons.GetIconCount()) + "|");
}

bool wxFrame::ShowFullScreen(bool fullscreen, long style)
{
    (void)style;
    SrTop* t = top_of(this);
    if (!t || !t->sdl) return false;
    SDL_Window* sdl = t->sdl;
    // 幂等：已是目标态就不重复切换（重复切换正是当年僵尸态的触发条件）。
    if (fullscreen == IsFullScreen()) return true;

    ++t->fsGeneration;
    if (fullscreen) {
        SDL_GetWindowPosition(sdl, &t->windowedX, &t->windowedY);
        SDL_GetWindowSize(sdl, &t->windowedW, &t->windowedH);
        t->windowedMaximized = (SDL_GetWindowFlags(sdl) & SDL_WINDOW_MAXIMIZED) != 0;
        // SDL3 语义：true = 桌面全屏（不切显示模式），对阅读器这是唯一合理的一种。
        if (!SDL_SetWindowFullscreen(sdl, true)) {
            // 回退：去边框 + 最大化。失败要能看见，不许静默降级成「看起来全屏」。
            plat::debug_log("[wx] 真全屏被拒，回退去边框+最大化|" + std::string(SDL_GetError()) + "|");
            SDL_SetWindowBordered(sdl, false);
            SDL_MaximizeWindow(sdl);
            t->softFullscreen = true;
        }
    } else {
        if (t->softFullscreen) {
            SDL_RestoreWindow(sdl);
            SDL_SetWindowBordered(sdl, true);
            t->softFullscreen = false;
        } else {
            SDL_SetWindowFullscreen(sdl, false);
        }
        if (t->windowedW > 0 && t->windowedH > 0) {
            SDL_SetWindowPosition(sdl, t->windowedX, t->windowedY);
            SDL_SetWindowSize(sdl, t->windowedW, t->windowedH);
            if (t->windowedMaximized) SDL_MaximizeWindow(sdl);
        }
    }
    SDL_SyncWindow(sdl);

    // 切换后自证：窗口不许被藏起来。当年「无窗口僵尸态」的表征就是这里为真而没人查。
    const SDL_WindowFlags flags = SDL_GetWindowFlags(sdl);
    if (flags & SDL_WINDOW_HIDDEN) {
        plat::debug_log("[wx] 全屏切换后窗口处于隐藏态，强制重新显示|gen=" +
                        std::to_string(t->fsGeneration) + "|");
        SDL_ShowWindow(sdl);
    }
    after_geometry_change(t);
    const bool ok = IsFullScreen() == fullscreen;
    if (!ok)
        plat::debug_log("[wx] ShowFullScreen 请求未生效|want=" + std::string(fullscreen ? "1" : "0") +
                        "|now=" + std::string(IsFullScreen() ? "1" : "0") +
                        "|soft=" + std::string(t->softFullscreen ? "1" : "0") +
                        "|gen=" + std::to_string(t->fsGeneration) + "|");
    return ok;
}

long long plat::paint_count = 0;   // SR_LOOP_STATS：paint_toplevel 调用次数
double plat::last_direct_lock_ms = 0.0;
double plat::last_direct_conv_ms = 0.0;
double plat::last_direct_upd_ms = 0.0;
double plat::last_tree_walk_ms = 0.0;
int plat::last_tree_nodes = 0;
double plat::last_tree_fill_us = 0.0;   // 本帧全部节点背景填充耗时（walk 的一部分）

namespace {
// 整帧绘制耗时（含所有提前 return 分支），SR_PAINT_STATS / SR_LOOP_STATS 用。
struct SrPaintTimer {
    std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
    ~SrPaintTimer() {
        plat::last_toplevel_ms = std::chrono::duration<double, std::milli>(
                                  std::chrono::steady_clock::now() - t0).count();
    }
};
} // namespace

// 跳转帧标记：App 侧远跳/采纳时调一次，下一次 paint_toplevel 记成 kind=2，
// 便于把「跳转帧」从滚动帧与空闲帧里剔出去（跳转帧含异步排版，不代表稳态成本）。
static std::atomic<int> g_frameJump{0};

void plat::mark_jump_frame()
{
    g_frameJump.store(1, std::memory_order_relaxed);
}

// 弹层圆角（角部回填）：弹层在本兼容层里是**主窗内的浮层**（is_toplevel_type 排除
// wxPopupWindow），没有自己的窗口 alpha。「角外透出底下内容」只能这么做：画子树之前
// 把弹层四个圆角方块的原像素存下来，画完之后按圆弧覆盖率回填。
//   覆盖率 0  → 逐位还原原像素（角外；判据要求与 base 帧逐像素相等）
//   覆盖率 1  → 保留弹层画的内容（角内）
//   0<cov<1   → 线性混合（软边，不出锯齿）
struct CornerSnap {
    int r = 0;
    int x[4] = {0, 0, 0, 0};
    int y[4] = {0, 0, 0, 0};
    std::vector<unsigned char> orig[4];
};

static void corner_snap_collect(wxWindow* w, double scale, std::vector<CornerSnap>& out)
{
    if (!w || !w->impl_) return;
    for (wxWindow* c : w->children_) {
        if (!c || !c->impl_) continue;
        if (!c->impl_->hidden && c->impl_->cornerRadiusDip > 0) {
            const wxRect& rr = c->impl_->rect;
            const int rd = static_cast<int>(std::lround(c->impl_->cornerRadiusDip * scale));
            const int x0 = static_cast<int>(std::lround(rr.x * scale));
            const int y0 = static_cast<int>(std::lround(rr.y * scale));
            const int x1 = static_cast<int>(std::lround((rr.x + rr.width) * scale)) - rd;
            const int y1 = static_cast<int>(std::lround((rr.y + rr.height) * scale)) - rd;
            if (rd > 0) {
                CornerSnap cs;
                cs.r = rd;
                cs.x[0] = x0; cs.y[0] = y0;   // 左上
                cs.x[1] = x1; cs.y[1] = y0;   // 右上
                cs.x[2] = x0; cs.y[2] = y1;   // 左下
                cs.x[3] = x1; cs.y[3] = y1;   // 右下
                out.push_back(std::move(cs));
            }
        }
        corner_snap_collect(c, scale, out);
    }
}

static void corner_snap_copy(SrSoftCanvas* canvas, CornerSnap& cs, bool save)
{
    const int pw = canvas->width(), ph = canvas->height();
    unsigned char* px = canvas->pixels();
    const int r = cs.r;
    for (int k = 0; k < 4; ++k) {
        if (save) cs.orig[k].resize(static_cast<size_t>(r) * static_cast<size_t>(r) * 4);
        for (int j = 0; j < r; ++j) {
            for (int i = 0; i < r; ++i) {
                const int xi = std::clamp(cs.x[k] + i, 0, pw - 1);
                const int yi = std::clamp(cs.y[k] + j, 0, ph - 1);
                unsigned char* dst = px + (static_cast<size_t>(yi) * pw + xi) * 4;
                const size_t at = (static_cast<size_t>(j) * r + i) * 4;
                if (save) {
                    std::memcpy(cs.orig[k].data() + at, dst, 4);
                } else {
                    // 圆弧覆盖率：方块是按角锚定的（右/下角从左/上边缘量起），所以四个角
                    // 用同一个公式——圆心在方块内侧那个角，取到方块锚定角的距离。
                    const double dx = r - (i + 0.5);
                    const double dy = r - (j + 0.5);
                    const double dist = std::sqrt(dx * dx + dy * dy);
                    // 覆盖率用 4×4 子采样解析求：点采样会把「与圆弧擦边」的像素误判成
                    // 绝对角外（实测差 0.1 px 就翻面），子采样才是像素真实的覆盖比例。
                    const double dx0 = r - (i + 1.0);
                    const double dy0 = r - (j + 1.0);
                    int hits = 0;
                    for (int sy4 = 0; sy4 < 4; ++sy4) {
                        for (int sx4 = 0; sx4 < 4; ++sx4) {
                            const double sxx = dx0 + (sx4 + 0.5) * 0.25;
                            const double syy = dy0 + (sy4 + 0.5) * 0.25;
                            if (sxx * sxx + syy * syy <= r * r) ++hits;
                        }
                    }
                    double cov = hits / 16.0;
                    if (cov >= 1.0) continue;
                    const unsigned char* o = cs.orig[k].data() + at;
                    if (cov <= 0.0) {
                        std::memcpy(dst, o, 4);
                    } else {
                        for (int ch = 0; ch < 4; ++ch)
                            dst[ch] = static_cast<unsigned char>(std::lround(
                                dst[ch] * cov + o[ch] * (1.0 - cov)));
                    }
                }
            }
        }
    }
}

static void paint_toplevel(SrTop* t)
{
    if (!t->sdl) return;
    ++plat::paint_count;
    SrPaintTimer srPaintTimer;
    const bool srPaintTrace = std::getenv("SR_PAINT_TRACE") != nullptr;
    const std::chrono::steady_clock::time_point srPaintT0 = srPaintTimer.t0;
    // 分段耗时（µs）：setup=尺寸/脏区，bg=背景填充，tree=子窗树绘制（含 App 正文），
    // conv=RGBA→窗口表面转换，up=SDL_UpdateWindowSurfaceRects 上传。
    // 输出到独立文件 sr_top_paint_stats.txt（App 侧那行写 sr_paint_stats.txt，不混）。
    using SrClock = std::chrono::steady_clock;
    auto us_since = [](SrClock::time_point a) {
        return std::chrono::duration<double, std::micro>(SrClock::now() - a).count();
    };
    static const bool srPaintStats = std::getenv("SR_PAINT_STATS") != nullptr;
    static FILE* srTopFp = nullptr;
    static SrClock::time_point srPrevEnd = srPaintT0;
    static long long srTopFrames = 0;
    if (srPaintStats && !srTopFp) {
        const char* dir = std::getenv("SR_SETTINGS_DIR");
        std::string path = dir && *dir ? std::string(dir) : std::string(".");
        if (path.back() != '/' && path.back() != '\\') path += '/';
        path += "sr_top_paint_stats.txt";
        srTopFp = plat::fopen_utf8(path, "wb");
    }
    double srUsSetup = 0.0, srUsBg = 0.0, srUsTree = 0.0, srUsConv = 0.0, srUsUp = 0.0;
    auto emit_paint_stats = [&](bool direct) {
        if (!srPaintStats || !srTopFp) return;
        const SrClock::time_point now = SrClock::now();
        const double gapMs = std::chrono::duration<double, std::milli>(now - srPrevEnd).count();
        srPrevEnd = now;
        const int kind = (plat::paint_count == 1)
                             ? 1
                             : (g_frameJump.exchange(0, std::memory_order_relaxed) ? 2 : 0);
        const double walkUs = plat::last_tree_walk_ms * 1000.0;
        const double wpn = plat::last_tree_nodes > 0 ? walkUs / plat::last_tree_nodes : 0.0;
        stats::stats_printf(srTopFp, stats::kTopPaintFormat, kind, direct ? 1 : 0, gapMs,
                            srUsSetup, srUsBg, srUsTree, srUsConv, srUsUp, walkUs,
                            plat::last_tree_nodes, wpn,
                            std::chrono::duration<double, std::micro>(now - srPaintT0).count(),
                            plat::last_tree_fill_us);
        ++srTopFrames;
        std::fflush(srTopFp);   // 每帧落盘：进程被杀也不丢采样
    };
    int pw = 0, ph = 0;
    SDL_GetWindowSizeInPixels(t->sdl, &pw, &ph);
    if (pw <= 0 || ph <= 0) return;
    // SDL 窗口尺寸即物理像素；缩放取显示器 DPI（Win 上 GetWindowSize==InPixels），
    // 有界面缩放覆盖值时用覆盖值（窗口物理像素不变，DIP 视口按倍率变化）。
    double scale = top_scale(t);
    if (scale <= 0.01) scale = 1.0;
    t->scale = scale;

    g_bgTrace = std::getenv("SR_PAINT_BGFILL_TRACE") != nullptr && t->dirtyAll;
    if (t->surfW != pw || t->surfH != ph || !t->surface) {
        t->surface = std::make_unique<SrSoftCanvas>(pw, ph);
        t->surfW = pw;
        t->surfH = ph;
        t->dirty = true;
        t->dirtyAll = true;
    }
    if (!t->surface) return;

    const int lw = static_cast<int>(std::ceil(pw / scale));
    const int lh = static_cast<int>(std::ceil(ph / scale));
    SrIRect dirtyLog;
    if (t->dirtyAll) {
        dirtyLog.setLTRB(0, 0, lw, lh);
    } else {
        dirtyLog = t->dirtyRect;
        dirtyLog.fLeft = std::max(0, dirtyLog.fLeft);
        dirtyLog.fTop = std::max(0, dirtyLog.fTop);
        dirtyLog.fRight = std::min(lw, dirtyLog.fRight);
        dirtyLog.fBottom = std::min(lh, dirtyLog.fBottom);
        if (dirtyLog.fLeft >= dirtyLog.fRight || dirtyLog.fTop >= dirtyLog.fBottom) {
            t->dirty = false;
            t->dirtyAll = false;
            return;
        }
    }
    const int px0 = std::max(0, static_cast<int>(std::floor(dirtyLog.fLeft * scale)));
    const int py0 = std::max(0, static_cast<int>(std::floor(dirtyLog.fTop * scale)));
    const int px1 = std::min(pw, static_cast<int>(std::ceil(dirtyLog.fRight * scale)));
    const int py1 = std::min(ph, static_cast<int>(std::ceil(dirtyLog.fBottom * scale)));
    if (px1 <= px0 || py1 <= py0) {
        t->dirty = false;
        t->dirtyAll = false;
        return;
    }
    const int dw = px1 - px0, dh = py1 - py0;
    if (std::getenv("SR_DEBUG")) {
        static int fn = 0;
        if (++fn % 20 == 1) {
            char db[192];
            std::snprintf(db, sizeof(db), "[dirty] all=%d %d,%d-%d,%d\n", (int)t->dirtyAll,
                          px0, py0, px1, py1);
            plat::debug_log(db);
        }
    }

    SrSoftCanvas* canvas = t->surface.get();
    canvas->save();
    canvas->setMatrixIdentity();
    canvas->clipRect(px0, py0, dw, dh);
    // 顶层背景填充交给 paint_one 的「不透明覆盖」判据统一处理：原来的第一层子窗检查
    // 恒为假（真正覆盖窗口的正文画布在第二层），所以整幅底色一直白填。bg 段现在只统计
    // 顶层自己那份填充（被子树覆盖时为 0），全部节点填充另计 fill 列。
    srUsSetup = us_since(srPaintT0);
    g_paint_fill_us = 0.0;
    g_paint_root_fill_us = 0.0;
    g_paint_root = t->win;
    canvas->scale(t->scale);
    const SrIRect prevDirty = g_paint_dirty;
    g_paint_dirty = dirtyLog;
    if (srPaintTrace) {
        std::fprintf(stderr, "[tree] top=%p %dx%d 1st-level:\n", (void*)t->win, pw, ph);
        for (wxWindow* c : t->win->children_) {
            if (!c || !c->impl_) continue;
            std::fprintf(stderr, "  %p %d,%d %dx%d hidden=%d shown=%d label=%s\n", (void*)c,
                         c->impl_->rect.x, c->impl_->rect.y,
                         c->impl_->rect.width, c->impl_->rect.height,
                         (int)c->impl_->hidden, (int)c->IsShown(), c->GetLabel().ToStdString().c_str());
        }
        std::fflush(stderr);
    }
    const double evBefore = g_paint_event_ms;
    g_paint_nodes = 0;
    std::vector<CornerSnap> corner_snaps;
    corner_snap_collect(t->win, t->scale, corner_snaps);
    for (CornerSnap& cs : corner_snaps) corner_snap_copy(canvas, cs, true);
    paint_one(t->win, canvas, t->scale, 0, 0, 0, 0);
    plat::last_tree_nodes = g_paint_nodes;
    const double evFrame = g_paint_event_ms - evBefore;   // 本帧子窗 paint 事件累计（ms）
    g_paint_dirty = prevDirty;
    g_paint_root = nullptr;
    canvas->restore();
    for (CornerSnap& cs : corner_snaps) corner_snap_copy(canvas, cs, false);
    const auto srPaintT1 = std::chrono::steady_clock::now();
    srUsBg = g_paint_root_fill_us;
    plat::last_tree_fill_us = g_paint_fill_us;
    srUsTree = std::chrono::duration<double, std::micro>(srPaintT1 - srPaintT0).count()
             - srUsSetup - srUsBg;
    plat::last_tree_walk_ms = srUsTree / 1000.0 - evFrame;
    if (srPaintTrace) {
        std::fprintf(stderr, "[paint.tree] event=%.1f\n", g_paint_event_ms);
        std::fflush(stderr);
    }
    g_paint_event_ms = 0.0;

    // 直写落屏已上屏：跳过软件缓冲→SDL 转换。
    if (t->skipReadback) {
        if (std::getenv("SR_IMGCHAIN")) {
            // SIMP-38 取证（env 门控，生产路径零开销）：直写只覆盖画布那一片，
            // 其它压在上面的子窗口本帧像素会被丢弃——把它们的清单记下来。
            std::string visible;
            collect_visible_in(t->win, t, t->directRect, visible, nullptr);
            imgchain_log("skip_readback", "n=%lld direct=%d,%d-%d,%d subs=%s",
                         plat::paint_count, t->directRect.fLeft, t->directRect.fTop,
                         t->directRect.fRight, t->directRect.fBottom, visible.c_str());
        }
        if (srPaintTrace) {
            std::fprintf(stderr, "[paint] skipReadback direct=%d,%d-%d,%d\n",
                         t->directRect.fLeft, t->directRect.fTop,
                         t->directRect.fRight, t->directRect.fBottom);
            std::fflush(stderr);
        }
        // 画布已直写上屏；仅转换脏区中画布以外的部分（TOC/状态栏等）。
        SDL_Surface* ws = SDL_GetWindowSurface(t->sdl);
        if (ws) {
            if (SDL_LockSurface(ws)) {
                const int dx0 = std::max(px0, t->directRect.fLeft);
                const int dy0 = std::max(py0, t->directRect.fTop);
                const int dx1 = std::min(px1, t->directRect.fRight);
                const int dy1 = std::min(py1, t->directRect.fBottom);
                const int bpp = SDL_BYTESPERPIXEL(ws->format);
                const unsigned char* base = t->surface->pixels();
                // 使用 SDL_PIXELFORMAT_RGBA32 明确指定内存布局为 R,G,B,A（端无关），
                // 替代仅在 LE 下正确的 SDL_PIXELFORMAT_ABGR8888。
                constexpr SDL_PixelFormat kSrcFormat = SDL_PIXELFORMAT_RGBA32;
                auto conv = [&](int x0, int y0, int x1, int y1) {
                    if (x0 >= x1 || y0 >= y1) return;
                    const int cw = x1 - x0, ch = y1 - y0;
                    unsigned char* dst = static_cast<unsigned char*>(ws->pixels) +
                                         static_cast<size_t>(y0) * ws->pitch + static_cast<size_t>(x0) * bpp;
                    const unsigned char* src = base + (static_cast<size_t>(y0) * pw + x0) * 4;
                    if (convert_rgba32_to_surface(src, cw, ch, pw * 4, dst, ws->pitch, ws,
                                                    SDL_GetPixelFormatDetails(ws->format))) {
                        SDL_Rect r{x0, y0, cw, ch};
                        SDL_UpdateWindowSurfaceRects(t->sdl, &r, 1);
                    }
                };
                conv(px0, py0, dx0, py1);   // 左
                conv(dx1, py0, px1, py1);   // 右
                conv(dx0, py0, dx1, dy0);   // 上
                conv(dx0, dy1, dx1, py1);   // 下
                SDL_UnlockSurface(ws);
            }
        }
        t->directRect.setEmpty();
        t->skipReadback = false;
        t->dirty = false;
        t->dirtyAll = false;
        t->dirtyRect.setEmpty();
        srUsConv = us_since(srPaintT1);
        emit_paint_stats(true);
        return;
    }

    SDL_Surface* ws = SDL_GetWindowSurface(t->sdl);
    if (!ws) {
        if (srPaintTrace) {
            std::fprintf(stderr, "[paint] no window surface: %s\n", SDL_GetError());
            std::fflush(stderr);
        }
        return;
    }
    // 软件缓冲内存字节序 R,G,B,A；使用 SDL_PIXELFORMAT_RGBA32 明确指定内存布局（端无关）。
    t->directValid = false;   // 整帧由合成缓冲重写，表面上已不等于上次直写帧
    const auto srPaintT2 = std::chrono::steady_clock::now();
    if (SDL_LockSurface(ws)) {
        const int bpp = SDL_BYTESPERPIXEL(ws->format);
        unsigned char* dst = static_cast<unsigned char*>(ws->pixels) +
                             static_cast<size_t>(py0) * static_cast<size_t>(ws->pitch) +
                             static_cast<size_t>(px0) * static_cast<size_t>(bpp);
        const unsigned char* src = t->surface->pixels() +
                                   (static_cast<size_t>(py0) * pw + px0) * 4;
        constexpr SDL_PixelFormat kSrcFormat = SDL_PIXELFORMAT_RGBA32;
        if (convert_rgba32_to_surface(src, dw, dh, pw * 4, dst, ws->pitch, ws,
                                         SDL_GetPixelFormatDetails(ws->format))) {
            const auto srPaintT3 = std::chrono::steady_clock::now();
            srUsConv = std::chrono::duration<double, std::micro>(srPaintT3 - srPaintT2).count();
            const SrClock::time_point srUpStart = SrClock::now();
            SDL_Rect rect{px0, py0, dw, dh};
            SDL_UpdateWindowSurfaceRects(t->sdl, &rect, 1);
            srUsUp = us_since(srUpStart);
            const auto srPaintT4 = std::chrono::steady_clock::now();
            emit_paint_stats(false);
            t->dirty = false;
            t->dirtyAll = false;
            t->dirtyRect.setEmpty();
            if (srPaintTrace) {
                const double ms = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - srPaintT0).count();
                const auto wall = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count();
                auto seg = [](auto a, auto b) {
                    return std::chrono::duration<double, std::milli>(b - a).count();
                };
                std::fprintf(stderr,
                             "[paint] t=%lld win=%p %dx%d dirty=%dx%d %.2fms tree=%.1f read=%.1f conv=%.1f upd=%.1f\n",
                             (long long)wall, (void*)t->win, pw, ph, dw, dh, ms,
                             seg(srPaintT0, srPaintT1), seg(srPaintT1, srPaintT2),
                             seg(srPaintT2, srPaintT3), seg(srPaintT3, srPaintT4));
                std::fflush(stderr);
            }
        } else if (srPaintTrace) {
            std::fprintf(stderr, "[paint] convert failed %dx%d: %s\n", dw, dh, SDL_GetError());
            std::fflush(stderr);
        }
        SDL_UnlockSurface(ws);
    } else if (srPaintTrace) {
        std::fprintf(stderr, "[paint] lock surface failed: %s\n", SDL_GetError());
        std::fflush(stderr);
    }
}

// 像素等价回归：把顶层窗口当前表面（= 屏幕上用户所见的合成结果）写成 PNG。
// 只用于测试钩子；走 SDL 窗口表面，所以含直写落屏的正文与所有子窗底色。
// 同 dump_window_png，但保留 alpha 通道。弹层圆角判据 B（角部真透明）只能从带 alpha
// 的窗口表面读出来：24 位 PNG 会把「透明角」和「菜单底色的角」存成同一张图。
bool plat::dump_window_png_alpha(wxWindow* w, const std::string& utf8_path)
{
    SrTop* t = top_of(w);
    if (!t || !t->sdl || utf8_path.empty()) return false;
    SDL_Surface* ws = SDL_GetWindowSurface(t->sdl);
    if (!ws || ws->w <= 0 || ws->h <= 0) return false;
    const int n = ws->w * ws->h;
    std::vector<unsigned char> rgba(static_cast<size_t>(n) * 4);
    bool ok = false;
    if (SDL_LockSurface(ws)) {
        ok = SDL_ConvertPixels(ws->w, ws->h, ws->format, ws->pixels, ws->pitch,
                               SDL_PIXELFORMAT_RGBA32, rgba.data(), ws->w * 4);
        SDL_UnlockSurface(ws);
    }
    if (!ok) return false;
    wxImage img(ws->w, ws->h, false);
    if (!img.Ok() || !img.GetData()) return false;
    img.InitAlpha();
    unsigned char* rgb = img.GetData();
    unsigned char* alp = img.GetAlpha();
    if (!alp) return false;
    for (int i = 0; i < n; ++i) {
        rgb[i * 3 + 0] = rgba[static_cast<size_t>(i) * 4 + 0];
        rgb[i * 3 + 1] = rgba[static_cast<size_t>(i) * 4 + 1];
        rgb[i * 3 + 2] = rgba[static_cast<size_t>(i) * 4 + 2];
        alp[i] = rgba[static_cast<size_t>(i) * 4 + 3];
    }
    return img.SaveFile(wxString::FromUTF8(utf8_path), wxBITMAP_TYPE_PNG);
}

bool plat::dump_window_png(wxWindow* w, const std::string& utf8_path)
{
    SrTop* t = top_of(w);
    if (!t || !t->sdl || utf8_path.empty()) return false;
    SDL_Surface* ws = SDL_GetWindowSurface(t->sdl);
    if (!ws || ws->w <= 0 || ws->h <= 0) return false;
    std::vector<unsigned char> rgba(static_cast<size_t>(ws->w) * static_cast<size_t>(ws->h) * 4);
    bool ok = false;
    if (SDL_LockSurface(ws)) {
        ok = SDL_ConvertPixels(ws->w, ws->h, ws->format, ws->pixels, ws->pitch,
                               SDL_PIXELFORMAT_RGBA32, rgba.data(), ws->w * 4);
        SDL_UnlockSurface(ws);
    }
    if (!ok) return false;
    wxImage img(ws->w, ws->h, false);
    if (!img.Ok() || !img.GetData()) return false;
    unsigned char* rgb = img.GetData();
    for (size_t i = 0, n = static_cast<size_t>(ws->w) * static_cast<size_t>(ws->h); i < n; ++i) {
        rgb[i * 3 + 0] = rgba[i * 4 + 0];
        rgb[i * 3 + 1] = rgba[i * 4 + 1];
        rgb[i * 3 + 2] = rgba[i * 4 + 2];
    }
    return img.SaveFile(wxString::FromUTF8(utf8_path), wxBITMAP_TYPE_PNG);
}

void plat::paint_dirty_toplevels()
{
    for (SrTop* t : g_tops) {
        if (!t->dirty || !t->sdl) continue;
        if ((SDL_GetWindowFlags(t->sdl) & SDL_WINDOW_MINIMIZED) != 0) continue;
        if ((SDL_GetWindowFlags(t->sdl) & SDL_WINDOW_HIDDEN) != 0) continue;
        paint_toplevel(t);
    }
}

void plat::render_tree_to_canvas(wxWindow* win, SrSoftCanvas* canvas, double scale,
                                     int w, int h)
{
    (void)scale; // 调用方（wxWindowDC 离屏渲染）已对 canvas 应用 scale
    if (!win || !canvas) return;
    const SrIRect prevDirty = g_paint_dirty;
    g_paint_dirty.setLTRB(-1000000, -1000000, 1000000, 1000000);
    paint_one(win, canvas, scale > 0 ? scale : 1.0, 0, 0, 0, 0);
    g_paint_dirty = prevDirty;
    // paint_one 不负责顶层子窗（win 自身作为根），其子窗已在内部递归。
    (void)w;
    (void)h;
}

// ===========================================================================
// SDL 顶层窗口创建
// ===========================================================================
static void create_sdl_window(wxWindow* w, SrTop* t)
{
    if (t->sdl) return;
    const long style = w->style_;
    const bool popup = dynamic_cast<wxPopupWindow*>(w) != nullptr;
    Uint32 flags = SDL_WINDOW_HIDDEN;
    if (popup) {
        // 弹层 flag 在下方 popup 分支统一处理
    } else if ((style & wxBORDER_NONE) != 0 || (style & wxFRAME_TOOL_WINDOW) != 0) {
        flags |= SDL_WINDOW_BORDERLESS | SDL_WINDOW_UTILITY;
        if ((style & wxFRAME_TOOL_WINDOW) != 0) flags |= SDL_WINDOW_NOT_FOCUSABLE;
    } else {
        flags |= SDL_WINDOW_RESIZABLE;
    }
    if ((style & wxSTAY_ON_TOP) != 0) flags |= SDL_WINDOW_ALWAYS_ON_TOP;

    int x = SDL_WINDOWPOS_CENTERED, y = SDL_WINDOWPOS_CENTERED;
    const wxRect& r = w->impl_->rect;
    const bool hasPos = (r.x != wxDefaultCoord && r.y != wxDefaultCoord);
    if (hasPos) {
        x = r.x;
        y = r.y;
    }
    int cw = 640, ch = 480;
    if (r.width != wxDefaultCoord && r.width > 0) cw = r.width;
    if (r.height != wxDefaultCoord && r.height > 0) ch = r.height;

    // DIP→物理：窗口按显示缩放放大（wx GetSize/布局仍是逻辑 DIP）
    double dsc = 1.0;
    if (hasPos) {
        const wxPoint phys = plat::logical_to_physical(wxPoint(x, y));
        dsc = display_scale_at(phys.x, phys.y);
    } else {
        SDL_DisplayID pid = SDL_GetPrimaryDisplay();
        const float ps = pid ? SDL_GetDisplayContentScale(pid) : 0.0f;
        if (ps > 0.01f) dsc = static_cast<double>(ps);
    }
    if (g_ui_scale_override > 0.01) dsc = g_ui_scale_override;
    t->scale = dsc;
    const int pw = static_cast<int>(cw * dsc + 0.5);
    const int ph = static_cast<int>(ch * dsc + 0.5);

    const wxString ttl = w->GetTitle();
    const std::string title8 = plat::wide_to_utf8(ttl.wstr());
    if (popup) {
        // wxPopupWindow：无边框工具窗。不用 SDL_WINDOW_POPUP_MENU（Win 上焦点/坐标/
        // 呈现语义不稳定）；NOT_FOCUSABLE 保持主窗口键盘焦点不变，键盘经逻辑焦点链
        // （key_target）路由，与弹层语义一致。
        // 不再加 ALWAYS_ON_TOP：弹层是独立顶层窗，置顶会让主窗最小化后菜单仍浮在桌面
        // 最上层。改为创建后把 Win32 owner 设为主窗口 HWND（见 own_popup），由系统
        // 保证「随主窗最小化/隐藏、始终压在主窗之上、不越到其他应用前面」。
        flags |= SDL_WINDOW_BORDERLESS | SDL_WINDOW_UTILITY | SDL_WINDOW_NOT_FOCUSABLE;
        // 圆角弹层必须带透明缓冲：角外像素 alpha=0 才会透出桌面/底下的内容，
        // 不然「缺角 + 菜单底色」就是假圆角。
        if (w->impl_ && w->impl_->cornerRadiusDip > 0) flags |= SDL_WINDOW_TRANSPARENT;
        t->sdl = SDL_CreateWindow(title8.c_str(), pw, ph, flags);
    } else {
        t->sdl = SDL_CreateWindow(title8.c_str(), pw, ph, flags);
    }
    if (!t->sdl) {
        std::fprintf(stderr, "[sr] SDL popup/window create failed: %s\n", SDL_GetError());
        std::fflush(stderr);
        return;
    }
    if (popup) own_popup(t->sdl, w);
    if (hasPos) {
        const wxPoint phys = plat::logical_to_physical(wxPoint(x, y));
        SDL_SetWindowPosition(t->sdl, phys.x, phys.y);
    } else {
        SDL_SetWindowPosition(t->sdl, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
    }
    // 弹层（菜单/浮层）是 NOT_FOCUSABLE 独立窗口，启动文本输入只会让输入法
    // 把候选窗挂到一个永不可键入的窗口上。
    if (!popup) SDL_StartTextInput(t->sdl);
#if defined(_WIN32)
    apply_titlebar_sdl(t->sdl);
#endif
    mark_top_full(t);
}

// ===========================================================================
// 命中测试与坐标
// ===========================================================================
static wxWindow* hit_test(wxWindow* w, int x, int y)
{
    if (!w || !w->impl_) return nullptr;
    if (w->impl_->hidden) return nullptr;
    for (auto it = w->children_.rbegin(); it != w->children_.rend(); ++it) {
        wxWindow* c = *it;
        if (!c || !c->impl_ || c->impl_->hidden) continue;
        if (is_toplevel_type(c)) continue;
        const wxRect& r = c->impl_->rect;
        if (r.width > 0 && r.height > 0 && r.Contains(x, y)) {
            if (wxWindow* deep = hit_test(c, x - r.x, y - r.y)) return deep;
            return c;
        }
    }
    return w;
}

// 顶层客户坐标 → 目标窗口客户坐标
static wxPoint point_in(wxWindow* target, const wxPoint& topLeftPt)
{
    int x = topLeftPt.x, y = topLeftPt.y;
    for (wxWindow* p = target; p; p = p->parent_) {
        if (p->impl_ && p->impl_->top) break; // 到达顶层
        if (p->parent_) {
            x -= p->impl_->rect.x;
            y -= p->impl_->rect.y;
        }
    }
    return wxPoint(x, y);
}

static wxPoint toplevel_client_of_screen(SrTop* t)
{
    int x = 0, y = 0;
    if (t && t->sdl) SDL_GetWindowPosition(t->sdl, &x, &y);
    return plat::physical_to_logical(wxPoint(x, y));
}

// ===========================================================================
// 布局：sizer
// ===========================================================================
static int border_side(int flag, int which)
{
    // which: 0=left 1=right 2=top 3=bottom
    if (flag & wxALL) return true;
    switch (which) {
        case 0: return (flag & wxLEFT) != 0;
        case 1: return (flag & wxRIGHT) != 0;
        case 2: return (flag & wxTOP) != 0;
        case 3: return (flag & wxBOTTOM) != 0;
    }
    return false;
}

static wxSize sizer_min(wxSizer* s);

static wxSize item_min(const wxSizer::Item& it)
{
    if (it.window) {
        wxWindow* w = it.window;
        if (w->impl_ && w->impl_->hidden) return wxSize(0, 0); // wx：隐藏项不占空间
        wxSize best = w->GetBestSize();
        wxSize mn = w->GetMinSize();
        wxSize sz = best;
        if (mn.x > sz.x) sz.x = mn.x;
        if (mn.y > sz.y) sz.y = mn.y;
        return sz;
    }
    if (it.sizer) return sizer_min(it.sizer);
    if (it.stretch || it.proportion > 0) return wxSize(0, 0);
    return wxSize(it.spacer, it.spacer);
}

// 可伸缩项（proportion > 0）的最小长度只取显式 MinSize / 子 sizer 的 CalcMin。
// 不能用 GetBestSize()：它对没设 best 的普通窗口回落到「当前矩形」，把当前尺寸当成
// 下限会让布局变成单向棘轮——容器变窄后该子窗缩不回去（典型现象：目录展开后画布
// 仍是隐藏目录时的全宽，正文按全宽居中，于是相对可见区偏右约目录宽的一半）。
static wxSize stretch_item_min(const wxSizer::Item& it)
{
    if (!it.window) return item_min(it);
    wxWindow* w = it.window;
    if (w->impl_ && w->impl_->hidden) return wxSize(0, 0);
    const wxSize mn = w->GetMinSize();
    if (mn.x > 0 || mn.y > 0) return mn;
    if (w->GetSizer()) return w->GetSizer()->CalcMin();
    return wxSize(0, 0);
}

static wxSize sizer_min(wxSizer* s)
{
    if (!s) return wxSize(0, 0);
    const bool vert = s->IsVertical();
    int mainLen = 0, cross = 0;
    for (const wxSizer::Item& it : s->items_) {
        wxSize m = item_min(it);
        int b1 = border_side(it.flag, vert ? 2 : 0) ? it.border : 0;
        int b2 = border_side(it.flag, vert ? 3 : 1) ? it.border : 0;
        int bCross1 = border_side(it.flag, vert ? 0 : 2) ? it.border : 0;
        int bCross2 = border_side(it.flag, vert ? 1 : 3) ? it.border : 0;
        int len = vert ? m.y : m.x;
        int cw = vert ? m.x : m.y;
        mainLen += len + b1 + b2;
        cross = std::max(cross, cw + bCross1 + bCross2);
    }
    return vert ? wxSize(cross, mainLen) : wxSize(mainLen, cross);
}

static void layout_sizer(wxSizer* s, const wxRect& r);

static void layout_sizer_item(const wxSizer::Item& it, const wxRect& rect)
{
    if (it.window) it.window->SetSize(rect);
    else if (it.sizer) layout_sizer(it.sizer, rect);
}

static void layout_sizer(wxSizer* s, const wxRect& r)
{
    if (!s || s->items_.empty()) return;
    const bool vert = s->IsVertical();
    const int totalMain = vert ? r.height : r.width;
    const int totalCross = vert ? r.width : r.height;

    struct Run {
        int minLen = 0;
        int bMain1 = 0, bMain2 = 0, bCross1 = 0, bCross2 = 0;
        int proportion = 0;
        const wxSizer::Item* it = nullptr;
    };
    std::vector<Run> runs;
    int fixed = 0, stretchUnits = 0;
    for (const wxSizer::Item& it : s->items_) {
        Run run;
        run.it = &it;
        run.proportion = it.stretch ? std::max(1, it.proportion) : it.proportion;
        if (it.window && it.window->impl_ && it.window->impl_->hidden) {
            run.proportion = 0; // wx：隐藏项不参与布局分配
            run.minLen = 0;
            run.bMain1 = run.bMain2 = run.bCross1 = run.bCross2 = 0;
            runs.push_back(run);
            continue;
        }
        wxSize m = run.proportion > 0 ? stretch_item_min(it) : item_min(it);
        run.minLen = vert ? m.y : m.x;
        run.bMain1 = border_side(it.flag, vert ? 2 : 0) ? it.border : 0;
        run.bMain2 = border_side(it.flag, vert ? 3 : 1) ? it.border : 0;
        run.bCross1 = border_side(it.flag, vert ? 0 : 2) ? it.border : 0;
        run.bCross2 = border_side(it.flag, vert ? 1 : 3) ? it.border : 0;
        if (run.proportion > 0) stretchUnits += run.proportion;
        else fixed += run.minLen;
        fixed += run.bMain1 + run.bMain2;
        runs.push_back(run);
    }

    int extra = totalMain - fixed;
    int pos = vert ? r.y : r.x;
    for (const Run& run : runs) {
        const wxSizer::Item& it = *run.it;
        int len = run.proportion > 0
                      ? std::max(run.minLen, extra > 0 ? extra * run.proportion / stretchUnits : 0)
                      : run.minLen;
        pos += run.bMain1;
        int crossStart = vert ? r.x : r.y;
        int crossAvail = totalCross - run.bCross1 - run.bCross2;
        if (crossAvail < 0) crossAvail = 0;
        int crossLen;
        int crossOff = 0;
        wxSize best = run.proportion > 0 ? stretch_item_min(it) : item_min(it);
        int bestCross = vert ? best.x : best.y;
        if (it.flag & wxEXPAND) {
            crossLen = crossAvail;
        } else {
            crossLen = std::min(bestCross, crossAvail);
            if (it.flag & (vert ? wxALIGN_CENTER_HORIZONTAL : wxALIGN_CENTER_VERTICAL))
                crossOff = (crossAvail - crossLen) / 2;
        }
        wxRect rect;
        if (vert) rect = wxRect(crossStart + run.bCross1 + crossOff, pos, crossLen, len);
        else rect = wxRect(pos, crossStart + run.bCross1 + crossOff, len, crossLen);
        layout_sizer_item(it, rect);
        pos += len + run.bMain2;
    }
}

// ===========================================================================
// wxWindow 基础实现
// ===========================================================================
wxWindow::wxWindow(wxWindow* parent, wxWindowID id, const wxPoint& pos,
                   const wxSize& size, long style, const wxString& name)
{
    impl_ = new SrWin();
    parent_ = parent;
    id_ = id;
    name_ = name;
    style_ = style;
    impl_->rect.x = pos.x;
    impl_->rect.y = pos.y;
    impl_->rect.width = size.x;
    impl_->rect.height = size.y;
    if (parent_) parent_->add_child(this);
}

wxWindow::~wxWindow()
{
    // 顶层的焦点指针可能是本窗口：不清会让 SR_EVENT_WINDOW_FOCUS_GAINED 分支
    // 对已释放对象再读 m_alive/IsShownOnScreen（悬垂读，偶发崩溃）。
    if (impl_ && impl_->top && impl_->top->focus == this) impl_->top->focus = nullptr;
    if (g_focus == this) g_focus = nullptr;
    if (g_capture == this) {
        g_capture = nullptr;
        SDL_CaptureMouse(false);
    }
    if (g_hover == this) g_hover = nullptr;
    if (g_active == this) g_active = nullptr;
    while (!children_.empty()) {
        wxWindow* c = children_.back();
        // 先摘链再销毁：子窗析构靠它自己的 parent_ 才能把自己从 children_ 里摘掉，
        // 而下面那行恰好把 parent_ 置空——不先摘，children_ 里就永远留着已释放的指针，
        // 下一轮对它调虚析构就是跳到堆上的垃圾地址（AV on execute）。
        children_.pop_back();
        c->parent_ = nullptr;
        delete c;
    }
    destroy_top_state(this);
    if (parent_) parent_->remove_child(this);
    delete impl_->drop;
    impl_->drop = nullptr;
    delete sizer_;
    sizer_ = nullptr;
    delete impl_;
    impl_ = nullptr;
}

void wxWindow::add_child(wxWindow* c)
{
    if (!c) return;
    children_.push_back(c);
    c->m_parent = this; // 事件传播沿父链
}

void wxWindow::remove_child(wxWindow* c)
{
    auto it = std::find(children_.begin(), children_.end(), c);
    if (it != children_.end()) children_.erase(it);
}

void wxWindow::set_font_recursive(const wxFont& f)
{
    impl_->font = f;
    impl_->fontSet = true;
    for (wxWindow* c : children_) {
        if (c && c->impl_ && !c->impl_->fontSet) c->set_font_recursive(f);
    }
}

void wxWindow::notify_children_size()
{
    for (wxWindow* c : children_) {
        if (!c || !c->impl_) continue;
        if (c->impl_->hidden) continue;
        wxSize sz = c->GetSize();
        if (sz.x < 0 || sz.y < 0) continue;
        wxSizeEvent ev(sz, c->GetId());
        ev.SetEventObject(c);
        try { c->ProcessEvent(ev); } catch (...) {}
    }
}

void wxWindow::SetLabel(const wxString& s) { label_ = s; }

bool wxWindow::AcceptsFocus() const { return impl_ && impl_->enabled; }

bool wxWindow::AcceptsFocusFromKeyboard() const { return AcceptsFocus() && can_focus_; }

void wxWindow::on_focus(bool got)
{
    (void)got;
}

static void send_focus_event(wxWindow* w, wxEventType type)
{
    wxFocusEvent ev(type, w->GetId());
    ev.SetEventObject(w);
    w->ProcessEvent(ev);
}

void wxWindow::SetFocus()
{
    if (!impl_) return;
    if (!AcceptsFocus()) return;
    if (g_focus == this) return;
    wxWindow* old = g_focus;
    g_focus = this;
    if (SrTop* t = top_of(this)) t->focus = this;
    if (old && is_alive(old)) {
        old->on_focus(false);
        send_focus_event(old, wxEVT_KILL_FOCUS);
    }
    on_focus(true);
    send_focus_event(this, wxEVT_SET_FOCUS);
    mark_dirty(this);
}

wxWindow* wxWindow::FindFocus() { return g_focus; }

bool wxWindow::Show(bool show)
{
    if (!impl_) return true;
    SrTop* t = impl_->top;
    if (!t && is_toplevel_type(this)) t = ensure_top(this);
    if (t) {
        if (show) {
            if (!t->sdl) create_sdl_window(this, t);
            if (t->sdl) {
                SDL_ShowWindow(t->sdl);
                SDL_RaiseWindow(t->sdl);
                // 窗口创建前调用过 Maximize(true)（记忆最大化状态）时补应用，
                // 否则恢复启动会丢失最大化状态。
                if (t->maximized &&
                    !(SDL_GetWindowFlags(t->sdl) & SDL_WINDOW_MAXIMIZED))
                    SDL_MaximizeWindow(t->sdl);
            }
            mark_top_full(t);
            if (!g_active) g_active = this;
        } else if (t->sdl) {
            SDL_HideWindow(t->sdl);
        }
        plat::core_wake();
    } else {
        const bool was = impl_->hidden;
        if (std::getenv("SR_PAINT_TRACE") && was != !show) {
            std::fprintf(stderr, "[show] win=%p name=%s show=%d rect=%d,%d %dx%d\n",
                         (void*)this, GetName().ToStdString().c_str(), (int)show,
                         impl_->rect.x, impl_->rect.y, impl_->rect.width, impl_->rect.height);
            std::fflush(stderr);
        }
        impl_->hidden = !show;
        if (was != impl_->hidden) {
            if (parent_) parent_->Refresh(false);
            else mark_dirty(this);
        }
    }
    return true;
}

bool wxWindow::IsShown() const
{
    if (!impl_) return false;
    if (impl_->top) {
        return impl_->top->sdl && (SDL_GetWindowFlags(impl_->top->sdl) & SDL_WINDOW_HIDDEN) == 0;
    }
    if (is_toplevel_type(this)) return false; // 顶层窗口未经 Show() 不算可见
    return !impl_->hidden;
}

bool wxWindow::IsShownOnScreen() const
{
    for (const wxWindow* p = this; p; p = p->parent_) {
        if (!p->impl_) return false;
        if (p->impl_->top) return toplevel_shown(p->impl_->top);
        if (p->impl_->hidden) return false;
    }
    return false;
}

bool wxWindow::Enable(bool enable)
{
    if (!impl_) return true;
    const bool was = impl_->enabled;
    impl_->enabled = enable;
    if (was != enable) mark_dirty(this);
    return true;
}

bool wxWindow::IsEnabled() const { return impl_ && impl_->enabled; }

void wxWindow::SetSize(const wxRect& r)
{
    if (!impl_) return;
    SrTop* t = impl_->top;
    if (!t && is_toplevel_type(this)) t = ensure_top(this);
    if (t) {
        const bool sizeChanged = r.width != impl_->rect.width || r.height != impl_->rect.height;
        const bool posChanged = r.x != impl_->rect.x || r.y != impl_->rect.y;
        impl_->rect = r;
        if (t->sdl) {
            const double s = top_scale(t);
            if (r.width != wxDefaultCoord && r.width > 0 && r.height != wxDefaultCoord && r.height > 0 &&
                sizeChanged)
                SDL_SetWindowSize(t->sdl,
                                  static_cast<int>(r.width * s + 0.5),
                                  static_cast<int>(r.height * s + 0.5));
            if (posChanged && r.x != wxDefaultCoord && r.y != wxDefaultCoord) {
                const wxPoint pp = plat::logical_to_physical(wxPoint(r.x, r.y));
                SDL_SetWindowPosition(t->sdl, pp.x, pp.y);
            }
            if (sizeChanged || posChanged) mark_top_full(t);
        }
        Layout();
        if (sizeChanged) {
            wxSizeEvent ev(wxSize(r.width, r.height), GetId());
            ev.SetEventObject(this);
            ProcessEvent(ev);
        }
        if (sizeChanged || posChanged) plat::core_wake();
    } else {
        const bool sizeChanged = r.width != impl_->rect.width || r.height != impl_->rect.height;
        const bool posChanged = r.x != impl_->rect.x || r.y != impl_->rect.y;
        if (std::getenv("SR_PAINT_TRACE")) {
            std::fprintf(stderr, "[rect] win=%p name=%s %d,%d %dx%d -> %d,%d %dx%d\n",
                         (void*)this, GetName().ToStdString().c_str(),
                         impl_->rect.x, impl_->rect.y, impl_->rect.width, impl_->rect.height,
                         r.x, r.y, r.width, r.height);
            std::fflush(stderr);
        }
        if (!sizeChanged && !posChanged) return;
        impl_->rect = r;
        if (sizeChanged) {
            Layout();
            wxSizeEvent ev(wxSize(r.width, r.height), GetId());
            ev.SetEventObject(this);
            ProcessEvent(ev);
        }
        mark_dirty(this);
    }
}

void wxWindow::SetClientSize(int w, int h) { SetSize(wxRect(impl_ ? impl_->rect.x : 0, impl_ ? impl_->rect.y : 0, w, h)); }

void wxWindow::Move(int x, int y)
{
    if (!impl_) return;
    SrTop* t = impl_->top;
    if (t) {
        impl_->rect.x = x;
        impl_->rect.y = y;
        if (t->sdl) {
            const wxPoint pp = plat::logical_to_physical(wxPoint(x, y));
            SDL_SetWindowPosition(t->sdl, pp.x, pp.y);
        }
        plat::core_wake();
    } else {
        if (impl_->rect.x == x && impl_->rect.y == y) return;
        impl_->rect.x = x;
        impl_->rect.y = y;
        mark_dirty(this);
    }
}

wxPoint wxWindow::GetPosition() const
{
    if (impl_ && impl_->top && impl_->top->sdl) {
        int x = 0, y = 0;
        SDL_GetWindowPosition(impl_->top->sdl, &x, &y);
        return plat::physical_to_logical(wxPoint(x, y));
    }
    return impl_ ? wxPoint(impl_->rect.x, impl_->rect.y) : wxPoint();
}

wxPoint wxWindow::GetScreenPosition() const { return ClientToScreen(wxPoint(0, 0)); }

wxSize wxWindow::GetSize() const
{
    if (impl_ && impl_->top && impl_->top->sdl) {
        int w = 0, h = 0;
        SDL_GetWindowSize(impl_->top->sdl, &w, &h);
        // SDL 物理像素 → 逻辑 DIP
        const double s = top_scale(impl_->top);
        return wxSize(static_cast<int>(w / s + 0.5), static_cast<int>(h / s + 0.5));
    }
    return impl_ ? wxSize(impl_->rect.width, impl_->rect.height) : wxSize();
}

wxSize wxWindow::GetClientSize() const { return GetSize(); }

wxPoint wxWindow::ClientToScreen(const wxPoint& p) const
{
    wxPoint base(0, 0);
    for (const wxWindow* q = this; q; q = q->parent_) {
        if (q->impl_ && q->impl_->top) {
            // 需要累加中间祖先的偏移：此前直接赋值会丢掉更深层容器的位置。
            const wxPoint tc = toplevel_client_of_screen(q->impl_->top);
            base.x += tc.x;
            base.y += tc.y;
            break;
        }
        if (q->parent_) {
            base.x += q->impl_->rect.x;
            base.y += q->impl_->rect.y;
        }
    }
    return wxPoint(base.x + p.x, base.y + p.y);
}

void wxWindow::ClientToScreen(int* x, int* y) const
{
    wxPoint p = ClientToScreen(wxPoint(x ? *x : 0, y ? *y : 0));
    if (x) *x = p.x;
    if (y) *y = p.y;
}

wxPoint wxWindow::ScreenToClient(const wxPoint& p) const
{
    wxPoint base(0, 0);
    for (const wxWindow* q = this; q; q = q->parent_) {
        if (q->impl_ && q->impl_->top) {
            const wxPoint tc = toplevel_client_of_screen(q->impl_->top);
            base.x += tc.x;
            base.y += tc.y;
            break;
        }
        if (q->parent_) {
            base.x += q->impl_->rect.x;
            base.y += q->impl_->rect.y;
        }
    }
    return wxPoint(p.x - base.x, p.y - base.y);
}

void wxWindow::ScreenToClient(int* x, int* y) const
{
    wxPoint p = ScreenToClient(wxPoint(x ? *x : 0, y ? *y : 0));
    if (x) *x = p.x;
    if (y) *y = p.y;
}

wxWindow* wxWindow::GetTopLevelParent() const { return wxGetTopLevelParent(const_cast<wxWindow*>(this)); }

void wxWindow::SetMinSize(const wxSize& s) { if (impl_) { impl_->minSize = s; impl_->minSet = true; } }
wxSize wxWindow::GetMinSize() const { return impl_ && impl_->minSet ? impl_->minSize : wxSize(0, 0); }
void wxWindow::SetMaxSize(const wxSize& s) { if (impl_) { impl_->maxSize = s; impl_->maxSet = true; } }
wxSize wxWindow::GetMaxSize() const { return impl_ && impl_->maxSet ? impl_->maxSize : wxSize(0, 0); }

int wxWindow::FromDIP(int v) const { return v; }
wxSize wxWindow::FromDIP(const wxSize& s) const { return s; }
wxSize wxWindow::GetDPI() const
{
    // 本兼容层的 API 坐标统一是逻辑 DIP（FromDIP 恒等，实际缩放由绘制 canvas
    // 的 scale 完成）。GetDPI() 是应用代码里 S(v)=v*GetDPI()/96 的换算基准，
    // 若这里返回物理 DPI（125%→120），这类代码会再乘一次缩放：窗口首次布局
    // 在 Show() 前（旧实现返回 96）按 1x 计算，Show() 后绘制按 1.25x 计算，
    // 导致设置页等缓存布局与页头/裁剪边界错位（章节标题被页头裁掉）。
    // 与 FromDIP 保持一致返回 96，缩放交给 canvas。
    return wxSize(96, 96);
}

double wxWindow::GetContentScaleFactor() const
{
    if (g_ui_scale_override > 0.01) return g_ui_scale_override;
    SrTop* t = top_of(const_cast<wxWindow*>(this));
    if (t && t->sdl) {
        const float s = SDL_GetWindowDisplayScale(t->sdl);
        if (s > 0.01f) return static_cast<double>(s);
        return t->scale > 0 ? t->scale : 1.0;
    }
    return t ? t->scale : 1.0;
}

void wxWindow::SetSizer(wxSizer* sizer, bool deleteOld)
{
    if (deleteOld && sizer_ && sizer_ != sizer) delete sizer_;
    sizer_ = sizer;
    if (sizer_) sizer_->owner_ = this;
    Layout();
}

void wxWindow::Layout()
{
    if (!sizer_) return;
    sizer_->Layout();
}

void wxWindow::Fit()
{
    wxSize best = GetBestSize();
    SetClientSize(best);
}

void wxWindow::Centre(int direction)
{
    (void)direction;
    wxRect area(0, 0, 0, 0);
    int idx = wxDisplay::GetFromWindow(this);
    if (idx < 0) idx = 0;
    wxDisplay disp(idx);
    area = disp.GetClientArea();
    // 全部在逻辑 DIP 下计算；写入 SDL 前再换算成物理像素。
    const wxSize sz = GetSize();
    int x = area.x + (area.width - sz.x) / 2;
    int y = area.y + (area.height - sz.y) / 2;
    if (impl_ && impl_->top && impl_->top->sdl) {
        impl_->rect.x = x;
        impl_->rect.y = y;
        const wxPoint pp = plat::logical_to_physical(wxPoint(x, y));
        SDL_SetWindowPosition(impl_->top->sdl, pp.x, pp.y);
    } else if (impl_) {
        impl_->rect.x = x;
        impl_->rect.y = y;
    }
}

void wxWindow::Refresh(bool eraseBackground, const wxRect* rect)
{
    (void)eraseBackground;
    SrTop* t = top_of(this);
    if (!t) return;
    if (!impl_) return;
    if (t->dirty && t->dirtyAll) return;
    int ox = 0, oy = 0;
    for (wxWindow* q = this; q && q != t->win; q = q->parent_) {
        if (!q->impl_) break;
        ox += q->impl_->rect.x;
        oy += q->impl_->rect.y;
    }
    // wx 语义：rect==nullptr 表示重绘“该窗口自身”的全部客户区（不是顶层整窗）。
    // 子窗刷新只把该子窗的顶层坐标矩形标脏，顶层绘制再按裁剪重绘覆盖区域。
    SrIRect r;
    if (rect) {
        r = SrIRect::MakeLTRB(ox + rect->x, oy + rect->y,
                              ox + rect->x + rect->width, oy + rect->y + rect->height);
    } else if (this == t->win) {
        const wxSize sz = GetSize();
        r = SrIRect::MakeLTRB(0, 0, std::max(0, sz.x), std::max(0, sz.y));
    } else {
        r = SrIRect::MakeLTRB(ox, oy, ox + impl_->rect.width, oy + impl_->rect.height);
    }
    if (r.fLeft >= r.fRight || r.fTop >= r.fBottom) return;
    if (!t->dirty) {
        t->dirty = true;
        t->dirtyAll = false;
        t->dirtyRect = r;
    } else {
        t->dirtyRect.join(r);
    }
    plat::core_wake();
}

void wxWindow::Update()
{
    SrTop* t = top_of(this);
    if (t && toplevel_shown(t)) paint_toplevel(t);
}

void wxWindow::paint_compat(wxDC& dc) { (void)dc; }

bool wxWindow::is_painting() const { return impl_ && impl_->paintDepth > 0; }

bool wxWindow::try_close(bool force)
{
    (void)force;
    wxCloseEvent ev(wxEVT_CLOSE_WINDOW, GetId());
    ev.SetEventObject(this);
    ProcessEvent(ev);
    if (ev.GetVeto()) return false;
    Destroy();
    return true;
}

bool wxWindow::Close(bool force) { return try_close(force); }

void wxWindow::Destroy()
{
    if (!is_alive(this)) return;
    // 先发 DESTROY（与 wx 相同：销毁前通知）
    {
        wxWindowDestroyEvent ev(GetId());
        ev.SetEventObject(this);
        try { ProcessEvent(ev); } catch (...) {}
    }
    // 递归销毁子窗（拷贝列表，销毁过程中 children_ 会被修改）
    std::vector<wxWindow*> kids = children_;
    for (wxWindow* c : kids) {
        if (is_alive(c)) c->Destroy();
    }
    children_.clear();
    destroy_top_state(this);
    if (parent_) parent_->remove_child(this);
    parent_ = nullptr;
    delete this;
}

void wxWindow::Raise()
{
    if (!parent_) return;
    auto it = std::find(parent_->children_.begin(), parent_->children_.end(), this);
    if (it != parent_->children_.end()) {
        parent_->children_.erase(it);
        parent_->children_.push_back(this);
    }
    SrTop* t = top_of(this);
    if (t && t->sdl) SDL_RaiseWindow(t->sdl);
}

void wxWindow::Lower()
{
    if (!parent_) return;
    auto it = std::find(parent_->children_.begin(), parent_->children_.end(), this);
    if (it != parent_->children_.end()) {
        parent_->children_.erase(it);
        parent_->children_.insert(parent_->children_.begin(), this);
    }
}

void wxWindow::CaptureMouse()
{
    g_capture = this;
    SDL_CaptureMouse(true);
}

void wxWindow::ReleaseMouse()
{
    if (g_capture == this) {
        g_capture = nullptr;
        SDL_CaptureMouse(false);
    }
}

bool wxWindow::HasCapture() const { return g_capture == this; }
wxWindow* wxWindow::GetCapture() { return g_capture; }

void wxWindow::SetCursor(const wxCursor& c)
{
    if (!impl_) return;
    impl_->cursor = c;
    if (g_hover == this) apply_cursor(this);
}

void wxWindow::SetDropTarget(wxDropTarget* t)
{
    if (!impl_) return;
    delete impl_->drop;
    impl_->drop = t;
}

wxDropTarget* wxWindow::GetDropTarget() const { return impl_ ? impl_->drop : nullptr; }
wxDropTarget* wxWindow::take_drop_target()
{
    if (!impl_) return nullptr;
    wxDropTarget* t = impl_->drop;
    impl_->drop = nullptr;
    return t;
}

void wxWindow::SetFont(const wxFont& f) { set_font_recursive(f); }
const wxFont& wxWindow::GetFont() const
{
    static const wxFont kDefault = wxSystemSettings::GetFont(wxSYS_DEFAULT_GUI_FONT);
    return (impl_ && impl_->fontSet) ? impl_->font : kDefault;
}
const wxFont& wxWindow::GetDefaultFont() const
{
    static const wxFont kDefault = wxSystemSettings::GetFont(wxSYS_DEFAULT_GUI_FONT);
    return kDefault;
}

void wxWindow::SetForegroundColour(const wxColour& c) { if (impl_) { impl_->fg = c; impl_->fgSet = c.IsOk(); } }
wxColour wxWindow::GetForegroundColour() const { return impl_ && impl_->fgSet ? impl_->fg : wxColour(0, 0, 0); }
void wxWindow::SetBackgroundColour(const wxColour& c) { if (impl_) { impl_->bg = c; impl_->bgSet = c.IsOk(); } }
wxColour wxWindow::GetBackgroundColour() const { return impl_ && impl_->bgSet ? impl_->bg : wxColour(240, 240, 240); }
void wxWindow::SetBackgroundStyle(int style) { if (impl_) impl_->bgStyle = style; }
int wxWindow::GetBackgroundStyle() const { return impl_ ? impl_->bgStyle : 0; }

void wxWindow::SetCornerRadiusDip(int dip)
{
    if (!impl_) return;
    // 已经建过 SDL 窗口就改不上了：透明缓冲只在创建的 flag 里给。
    if (impl_->top && impl_->top->sdl) return;
    impl_->cornerRadiusDip = dip > 0 ? dip : 0;
}

void wxWindow::SetTitle(const wxString& t)
{
    if (impl_ && impl_->top) {
        impl_->top->win = this;
        if (impl_->top->sdl) SDL_SetWindowTitle(impl_->top->sdl, plat::wide_to_utf8(t.wstr()).c_str());
    }
}

wxString wxWindow::GetTitle() const
{
    if (auto* tl = dynamic_cast<const wxTopLevelWindow*>(this)) return tl->title_;
    return wxString();
}

void wxWindow::Maximize(bool maximize)
{
    SrTop* t = top_of(this);
    if (t && t->sdl) {
        if (maximize) SDL_MaximizeWindow(t->sdl);
        else SDL_RestoreWindow(t->sdl);
    }
    if (t) t->maximized = maximize;
}

void wxWindow::Iconize(bool iconize)
{
    SrTop* t = top_of(this);
    if (t && t->sdl) {
        if (iconize) SDL_MinimizeWindow(t->sdl);
        else SDL_RestoreWindow(t->sdl);
    }
}

bool wxWindow::IsMaximized() const
{
    SrTop* t = top_of(const_cast<wxWindow*>(this));
    if (t && t->sdl) return (SDL_GetWindowFlags(t->sdl) & SDL_WINDOW_MAXIMIZED) != 0;
    return t && t->maximized;
}

bool wxWindow::IsIconized() const
{
    SrTop* t = top_of(const_cast<wxWindow*>(this));
    if (t && t->sdl) return (SDL_GetWindowFlags(t->sdl) & SDL_WINDOW_MINIMIZED) != 0;
    return false;
}

void wxWindow::SetMenuBar(wxMenuBar* bar)
{
    SrTop* t = top_of(this);
    if (!t && is_toplevel_type(this)) t = ensure_top(this);
    if (t) t->menubar = bar;
}

wxMenuBar* wxWindow::GetMenuBar() const
{
    SrTop* t = top_of(const_cast<wxWindow*>(this));
    return t ? t->menubar : nullptr;
}

void wxWindow::SetAcceleratorTable(const wxAcceleratorTable& table)
{
    SrTop* t = top_of(this);
    // 顶层窗口的 SrTop 在首次 Show/SetSize 时才创建；帧构造期调用
    // SetAcceleratorTable 若此时拿不到 top 会静默丢弃整张加速键表
    //（导致所有键盘快捷键失效）。
    if (!t && is_toplevel_type(this)) t = ensure_top(this);
    if (t) t->accel = table;
}

void wxWindow::SetAcceleratorTable(const wxAcceleratorTable* table)
{
    if (table) SetAcceleratorTable(*table);
}

wxSize wxWindow::DoGetBestSize() const
{
    if (impl_ && impl_->minSet) return impl_->minSize;
    if (sizer_) return sizer_->CalcMin();
    const wxRect& r = impl_->rect;
    if (r.width > 0 && r.height > 0) return wxSize(r.width, r.height);
    return wxSize(60, 20);
}

bool wxWindow::default_event(wxEvent& ev)
{
    if (ev.m_type == wxEVT_PAINT) {
        wxPaintDC dc(this);
        paint_compat(dc);
        return true;
    }
    if (ev.m_type == wxEVT_ERASE_BACKGROUND) return true;
    return false;
}

// ===========================================================================
// wxSizer
// ===========================================================================
wxSizer::~wxSizer() {}

wxSize wxSizer::CalcMin() const
{
    return sizer_min(const_cast<wxSizer*>(this));
}

void wxSizer::RecalcSizes()
{
    if (!owner_) return;
    wxSize sz = owner_->GetClientSize();
    layout_sizer(this, wxRect(0, 0, sz.x, sz.y));
}

void wxSizer::Add(wxWindow* w, int proportion, int flag, int border)
{
    Item it;
    it.window = w;
    it.proportion = proportion;
    it.flag = flag;
    it.border = border;
    items_.push_back(it);
}

void wxSizer::Add(wxSizer* s, int proportion, int flag, int border)
{
    Item it;
    it.sizer = s;
    it.proportion = proportion;
    it.flag = flag;
    it.border = border;
    items_.push_back(it);
}

void wxSizer::AddSpacer(int size)
{
    Item it;
    it.spacer = size;
    items_.push_back(it);
}

void wxSizer::AddStretchSpacer(int proportion)
{
    Item it;
    it.stretch = true;
    it.proportion = proportion;
    items_.push_back(it);
}

void wxSizer::Insert(size_t index, wxWindow* w, int proportion, int flag, int border)
{
    Item it;
    it.window = w;
    it.proportion = proportion;
    it.flag = flag;
    it.border = border;
    if (index > items_.size()) index = items_.size();
    items_.insert(items_.begin() + static_cast<long>(index), it);
}

void wxSizer::Insert(size_t index, wxSizer* s, int proportion, int flag, int border)
{
    Item it;
    it.sizer = s;
    it.proportion = proportion;
    it.flag = flag;
    it.border = border;
    if (index > items_.size()) index = items_.size();
    items_.insert(items_.begin() + static_cast<long>(index), it);
}

bool wxSizer::Detach(wxWindow* w)
{
    for (auto it = items_.begin(); it != items_.end(); ++it) {
        if (it->window == w) {
            items_.erase(it);
            return true;
        }
    }
    return false;
}

void wxSizer::Clear(bool deleteWindows)
{
    if (deleteWindows) {
        for (const Item& it : items_) {
            if (it.window && is_alive(it.window)) it.window->Destroy();
        }
    }
    items_.clear();
}

// ===========================================================================
// 内置控件
// ===========================================================================
static int line_height_px(const wxFont& f)
{
    // 与 Draw 层字号约定一致：pt→px（px 字体直接用 px）
    const float px = f.px_ > 0 ? static_cast<float>(f.px_)
                               : static_cast<float>(f.pt_ * 96.0 / 72.0);
    return static_cast<int>(std::ceil(px * 1.35)) + 2;
}

wxSize wxButton::DoGetBestSize() const
{
    if (impl_ && impl_->minSet) return impl_->minSize;
    wxScreenDC dc;
    dc.SetFont(GetFont());
    wxSize ts = dc.GetTextExtent(GetLabel());
    if (style_ & wxBU_EXACTFIT) return wxSize(ts.x + 12, ts.y + 8);
    return wxSize(ts.x + 28, ts.y + 10);
}

void wxButton::paint_compat(wxDC& dc)
{
    const wxRect r = GetRect();
    dc.SetPen(wxPen(wxColour(173, 173, 173), 1));
    dc.SetBrush(wxBrush(IsEnabled() ? wxColour(232, 232, 232) : wxColour(224, 224, 224)));
    dc.DrawRoundedRectangle(0, 0, r.width, r.height, 4);
    dc.SetFont(GetFont());
    dc.SetTextForeground(IsEnabled() ? wxColour(0, 0, 0) : wxColour(140, 140, 140));
    wxSize ts = dc.GetTextExtent(GetLabel());
    dc.DrawText(GetLabel(), (r.width - ts.x) / 2, (r.height - ts.y) / 2);
}

bool wxButton::default_event(wxEvent& ev)
{
    if (ev.m_type == wxEVT_LEFT_UP && IsEnabled()) {
        wxCommandEvent cmd(wxEVT_BUTTON, GetId());
        cmd.SetEventObject(this);
        ProcessEvent(cmd);
        return true;
    }
    return wxWindow::default_event(ev);
}

wxSize wxStaticText::DoGetBestSize() const
{
    if (impl_ && impl_->minSet) return impl_->minSize;
    wxScreenDC dc;
    dc.SetFont(GetFont());
    int maxW = 0;
    int lines = 1;
    const wxString& s = GetLabel();
    wxString cur;
    std::vector<wxString> parts;
    for (size_t i = 0; i < s.length(); ++i) {
        if (s[i] == L'\n') { parts.push_back(cur); cur = wxString(); }
        else cur += s[i];
    }
    parts.push_back(cur);
    lines = static_cast<int>(parts.size());
    for (const wxString& p : parts) {
        wxSize ts = dc.GetTextExtent(p);
        if (ts.x > maxW) maxW = ts.x;
    }
    int h = lines * line_height_px(GetFont());
    if (wrap_ > 0 && maxW > wrap_) maxW = wrap_;
    return wxSize(maxW, h);
}

void wxStaticText::Wrap(int width) { wrap_ = width; }

void wxStaticText::paint_compat(wxDC& dc)
{
    dc.SetFont(GetFont());
    dc.SetTextForeground(impl_ && impl_->fgSet ? impl_->fg : wxColour(0, 0, 0));
    const wxString& s = GetLabel();
    const int lh = line_height_px(GetFont());
    const wxRect r = GetRect();
    int maxW = r.width > 0 ? r.width : 2000;
    if (wrap_ > 0) maxW = wrap_;
    wxString cur;
    int y = 0;
    auto flushLine = [&](const wxString& line) {
        dc.DrawText(line, 0, y);
        y += lh;
    };
    wxString word;
    for (size_t i = 0; i <= s.length(); ++i) {
        const wchar_t c = i < s.length() ? s[i].GetValue() : L'\n';
        if (c == L'\n') {
            flushLine(cur);
            cur = wxString();
            continue;
        }
        cur += c;
        if (wrap_ > 0 && dc.GetTextExtent(cur).x > maxW) {
            // 回退一个字符换行
            if (cur.length() > 1) {
                wxString line = cur;
                line.RemoveLast(1);
                flushLine(line);
                cur = wxString(c);
            } else {
                flushLine(cur);
                cur = wxString();
            }
        }
    }
}

void wxStaticBitmap::SetBitmap(const wxBitmap& b)
{
    bitmap_ = b;
    Refresh(false);
}

void wxStaticBitmap::paint_compat(wxDC& dc)
{
    if (bitmap_.IsOk()) dc.DrawBitmap(bitmap_, 0, 0, false);
}

wxSize wxStaticBitmap::DoGetBestSize() const
{
    if (impl_ && impl_->minSet) return impl_->minSize;
    if (bitmap_.IsOk()) return wxSize(bitmap_.GetWidth(), bitmap_.GetHeight());
    return wxSize(0, 0);
}

// ===========================================================================
// wxTextCtrl
// ===========================================================================
wxTextCtrl::wxTextCtrl(wxWindow* parent, wxWindowID id, const wxString& value,
                       const wxPoint& pos, const wxSize& size, long style,
                       const wxString& name)
    : wxWindow(parent, id, pos, size, style, name)
{
    value_ = value;
    ins_ = static_cast<int>(value_.length());
    sel_ = ins_;
}

void wxTextCtrl::clamp_selection()
{
    const int len = static_cast<int>(value_.length());
    if (ins_ < 0) ins_ = 0;
    if (ins_ > len) ins_ = len;
    if (sel_ < 0) sel_ = 0;
    if (sel_ > len) sel_ = len;
}

void wxTextCtrl::fire_text()
{
    wxCommandEvent ev(wxEVT_TEXT, GetId());
    ev.SetEventObject(this);
    ProcessEvent(ev);
}

void wxTextCtrl::SetValue(const wxString& v)
{
    ClearPreedit();   // 程序改值 = 放弃正在进行的组字
    value_ = v;
    ins_ = 0;
    sel_ = 0;
    clamp_selection();
    Refresh(false);
    fire_text();
}

void wxTextCtrl::ChangeValue(const wxString& v)
{
    ClearPreedit();
    value_ = v;
    ins_ = 0;
    sel_ = 0;
    clamp_selection();
    Refresh(false);
}

void wxTextCtrl::SetInsertionPoint(int pos)
{
    ins_ = pos;
    sel_ = pos;
    clamp_selection();
}

void wxTextCtrl::GetSelection(long* from, long* to) const
{
    if (from) *from = selection_start();
    if (to) *to = selection_end();
}

void wxTextCtrl::SetSelection(long from, long to)
{
    ins_ = static_cast<int>(to < 0 ? value_.length() : to);
    sel_ = static_cast<int>(from < 0 ? 0 : from);
    clamp_selection();
    Refresh(false);
}

void wxTextCtrl::WriteText(const wxString& t)
{
    const int s0 = selection_start(), s1 = selection_end();
    std::wstring& s = value_.wstr();
    s = s.substr(0, static_cast<size_t>(s0)) + t.wstr() +
        s.substr(static_cast<size_t>(s1));
    ins_ = s0 + static_cast<int>(t.length());
    sel_ = ins_;
    clamp_selection();
    Refresh(false);
    fire_text();
}

bool wxTextCtrl::replace_selection(const wxString& t)
{
    WriteText(t);
    return true;
}

wxSize wxTextCtrl::DoGetBestSize() const
{
    if (impl_ && impl_->minSet) return impl_->minSize;
    const int h = line_height_px(GetFont()) + 6;
    return wxSize(120, h);
}

void wxTextCtrl::on_focus(bool got)
{
    // 失焦即放弃组字：输入法不会为已失焦的控件再发一次「清空」编辑事件，
    // 不主动清就会把上一处没提交的拼音串画到新控件上。
    if (!got) ClearPreedit();
    Refresh(false);
}

void wxTextCtrl::SetPreedit(const wxString& text, int caret)
{
    const int n = static_cast<int>(text.length());
    preedit_caret_ = std::clamp(caret, 0, n);
    if (preedit_ == text && preedit_caret_ == caret) return;
    preedit_ = text;
    Refresh(false);
    if (on_preedit_change) on_preedit_change();
}

void wxTextCtrl::ClearPreedit()
{
    if (preedit_.empty()) return;
    preedit_.clear();
    preedit_caret_ = 0;
    Refresh(false);
    if (on_preedit_change) on_preedit_change();
}

void wxTextCtrl::paint_compat(wxDC& dc)
{
    // 绘制由 default_event 的 wxEVT_PAINT 分支统一处理
    (void)dc;
}

static void clip_copy_cut(wxTextCtrl* tc, bool cut)
{
    const int s0 = tc->selection_start(), s1 = tc->selection_end();
    if (s1 > s0 && wxTheClipboard->Open()) {
        wxTheClipboard->SetData(
            new wxTextDataObject(wxString(tc->value_.wstr().substr(static_cast<size_t>(s0),
                                                                   static_cast<size_t>(s1 - s0)))));
        wxTheClipboard->Close();
    }
    if (cut) {
        std::wstring& s = tc->value_.wstr();
        s = s.substr(0, static_cast<size_t>(s0)) + s.substr(static_cast<size_t>(s1));
        tc->ins_ = tc->sel_ = s0;
        tc->Refresh(false);
        tc->fire_text();
    }
}

static void clip_paste(wxTextCtrl* tc)
{
    if (!wxTheClipboard->Open()) return;
    wxTextDataObject data;
    if (wxTheClipboard->GetData(data)) tc->replace_selection(data.GetText());
    wxTheClipboard->Close();
}

bool wxTextCtrl::default_event(wxEvent& ev)
{
    if (ev.m_type == wxEVT_KEY_DOWN) {
        wxKeyEvent& ke = static_cast<wxKeyEvent&>(ev);
        const int key = ke.GetKeyCode();
        const bool ctrl = ke.ControlDown();
        const bool shift = ke.ShiftDown();
        const int len = static_cast<int>(value_.length());
        if (ctrl) {
            switch (key) {
                case 'A': SelectAll(); Refresh(false); return true;
                case 'C': clip_copy_cut(this, false); return true;
                case 'X': clip_copy_cut(this, true); return true;
                case 'V': clip_paste(this); return true;
                // 未知 Ctrl 组合交回事件链（父窗/加速键表），否则输入框聚焦时
                // Ctrl+F 等全局快捷键会被这里静默吞掉。
                default: return false;
            }
        }
        auto moveCaret = [&](int d, bool select) {
            if (select) ins_ += d;
            else { ins_ += d; sel_ = ins_; }
            clamp_selection();
            Refresh(false);
        };
        switch (key) {
            case WXK_BACK:
                if (selection_end() > selection_start()) {
                    WriteText(wxString());
                } else if (ins_ > 0) {
                    value_.wstr().erase(static_cast<size_t>(ins_ - 1), 1);
                    ins_--; sel_ = ins_;
                    Refresh(false);
                    fire_text();
                }
                return true;
            case WXK_DELETE:
                if (selection_end() > selection_start()) {
                    WriteText(wxString());
                } else if (ins_ < len) {
                    value_.wstr().erase(static_cast<size_t>(ins_), 1);
                    sel_ = ins_;
                    Refresh(false);
                    fire_text();
                }
                return true;
            case WXK_LEFT: moveCaret(-1, shift); return true;
            case WXK_RIGHT: moveCaret(1, shift); return true;
            case WXK_HOME:
                if (shift) ins_ = 0; else { ins_ = 0; sel_ = 0; }
                clamp_selection(); Refresh(false);
                return true;
            case WXK_END:
                if (shift) ins_ = len; else { ins_ = len; sel_ = len; }
                clamp_selection(); Refresh(false);
                return true;
            case WXK_RETURN:
                if (style_ & wxTE_PROCESS_ENTER) {
                    wxCommandEvent cmd(wxEVT_TEXT_ENTER, GetId());
                    cmd.SetEventObject(this);
                    ProcessEvent(cmd);
                }
                return true;
            default:
                return true; // 文本输入走 SDL TEXT_INPUT
        }
    }
    if (ev.m_type == wxEVT_PAINT) {
        wxPaintDC dc(this);
        const wxRect r = GetRect();
        if (!(style_ & wxNO_BORDER)) {
            dc.SetPen(wxPen(wxColour(160, 160, 160), 1));
            dc.SetBrush(wxBrush(GetBackgroundColour()));
            dc.DrawRectangle(0, 0, r.width, r.height);
        } else {
            dc.SetBrush(wxBrush(GetBackgroundColour()));
            dc.SetPen(wxPen(GetBackgroundColour(), 1));
            dc.DrawRectangle(0, 0, r.width, r.height);
        }
        dc.SetFont(GetFont());
        const bool focused = (g_focus == this);
        const wxColour fg = (impl_ && impl_->fgSet) ? impl_->fg : wxColour(0, 0, 0);
        if (value_.empty() && !GetHint().empty() && !focused) {
            dc.SetTextForeground(wxColour(150, 150, 150));
            dc.DrawText(GetHint(), 3, 2);
        } else {
            const int s0 = selection_start(), s1 = selection_end();
            int x = 3;
            bool caretDrawn = false;
            // 插入符绘制：有组字串时先画下划线预编辑、再把插入符画在组字位置之后，
            // 并把输入法候选窗定位到组字光标处（算完前缀宽度再下发）。
            auto draw_caret = [&](int cx) {
                const int ch = line_height_px(GetFont()) - 4;
                if (!preedit_.empty()) {
                    dc.SetTextForeground(fg);
                    dc.DrawText(preedit_, cx, 3);
                    const wxSize ps = dc.GetTextExtent(preedit_);
                    dc.SetPen(wxPen(fg, 1));
                    const int uy = 3 + ps.y - 1;
                    dc.DrawLine(cx, uy, cx + ps.x, uy);
                    cx += dc.GetTextExtent(preedit_.Left(static_cast<size_t>(preedit_caret_))).x;
                }
                dc.SetPen(wxPen(fg, 1));
                dc.DrawLine(cx, 2, cx, 2 + ch);
                plat::update_ime_caret(this, cx, 2, ch);
            };
            for (int i = 0; i < static_cast<int>(value_.length()); ++i) {
                if (focused && i == ins_) {
                    draw_caret(x);
                    caretDrawn = true;
                }
                const bool selected = focused && i >= s0 && i < s1;
                const wchar_t ch = value_[i].GetValue();
                const wxString one(ch);
                wxSize cs = dc.GetTextExtent(one);
                if (selected) {
                    dc.SetBrush(wxBrush(wxColour(51, 153, 255)));
                    dc.SetPen(wxPen(wxColour(51, 153, 255), 1));
                    dc.DrawRectangle(x, 2, cs.x, r.height - 4);
                }
                dc.SetTextForeground(fg);
                dc.DrawText(one, x, 3);
                x += cs.x;
                if (x > r.width) break;
            }
            if (focused && !caretDrawn && ins_ >= static_cast<int>(value_.length())) {
                draw_caret(x);
            }
        }
        return true;
    }
    return wxWindow::default_event(ev);
}

// 鼠标点击定位插入点（简版：按累计宽度找最近字符边界）
static int text_index_at(wxTextCtrl* tc, int x)
{
    wxScreenDC dc;
    dc.SetFont(tc->GetFont());
    const std::wstring& s = tc->value_.wstr();
    int acc = 0;
    int i = 0;
    for (; i < static_cast<int>(s.size()); ++i) {
        const int w = dc.GetTextExtent(wxString(s[static_cast<size_t>(i)])).x;
        if (acc + w / 2 >= x - 3) break;
        acc += w;
    }
    return i;
}

static void text_click(wxTextCtrl* tc, int x)
{
    tc->SetInsertionPoint(text_index_at(tc, x));
    tc->Refresh(false);
}

// ===========================================================================
// wxSplitterWindow / wxSimplebook
// ===========================================================================
bool wxSplitterWindow::SplitVertically(wxWindow* w1, wxWindow* w2, int sashPosition)
{
    win1_ = w1;
    win2_ = w2;
    sash_ = sashPosition > 0 ? sashPosition : 1;
    split_ = true;
    Layout();
    return true;
}

bool wxSplitterWindow::Initialize(wxWindow* w)
{
    win1_ = w;
    win2_ = nullptr;
    split_ = false;
    Layout();
    return true;
}

bool wxSplitterWindow::Unsplit(wxWindow* toRemove)
{
    if (!toRemove) toRemove = win2_;
    if (toRemove == win1_) {
        if (win1_) win1_->Hide();
        if (win2_) win2_->Show();
    } else {
        if (win2_) win2_->Hide();
        if (win1_) win1_->Show();
    }
    split_ = false;
    Layout();
    Refresh(false);
    return true;
}

void wxSplitterWindow::Layout()
{
    const wxSize sz = GetClientSize();
    if (sz.x <= 0 || sz.y <= 0) return;
    const bool show1 = win1_ && win1_->IsShown();
    const bool show2 = win2_ && win2_->IsShown();
    if (split_ && show1 && show2) {
        const int sash = std::min(sash_, sz.x);
        win1_->SetSize(0, 0, sash, sz.y);
        win2_->SetSize(sash, 0, sz.x - sash, sz.y);
    } else if (show1 && win1_) {
        win1_->SetSize(0, 0, sz.x, sz.y);
    } else if (show2 && win2_) {
        win2_->SetSize(0, 0, sz.x, sz.y);
    }
}

wxSize wxSplitterWindow::DoGetBestSize() const
{
    if (impl_ && impl_->minSet) return impl_->minSize;
    return wxSize(100, 100);
}

bool wxSplitterWindow::default_event(wxEvent& ev)
{
    if (ev.m_type == wxEVT_SIZE) {
        Layout();
        return true;
    }
    return wxWindow::default_event(ev);
}

bool wxSimplebook::AddPage(wxWindow* page, const wxString& text, bool select, int imageId)
{
    (void)text;
    (void)imageId;
    if (!page) return false;
    pages_.push_back(page);
    if (pages_.size() == 1 || select) SetSelection(static_cast<int>(pages_.size() - 1));
    return true;
}

void wxSimplebook::SetSelection(int n)
{
    selection_ = n;
    for (size_t i = 0; i < pages_.size(); ++i) {
        if (pages_[i]) pages_[i]->Show(static_cast<int>(i) == n);
    }
}

bool wxSimplebook::DeletePage(size_t n)
{
    if (n >= pages_.size()) return false;
    pages_.erase(pages_.begin() + static_cast<long>(n));
    if (selection_ >= static_cast<int>(pages_.size()))
        selection_ = static_cast<int>(pages_.size()) - 1;
    SetSelection(selection_);
    return true;
}

bool wxSimplebook::DeleteAllPages()
{
    pages_.clear();
    selection_ = -1;
    return true;
}

// ===========================================================================
// wxDialog / wxPopupWindow
// ===========================================================================
bool wxDialog::Show(bool show) { return wxWindow::Show(show); }

bool wxDialog::try_close(bool force)
{
    (void)force;
    wxCloseEvent ev(wxEVT_CLOSE_WINDOW, GetId());
    ev.SetEventObject(this);
    ProcessEvent(ev);
    if (ev.GetVeto()) return false;
    if (modal_running_) EndModal(wxID_CANCEL);
    else Destroy();
    return true;
}

int wxDialog::ShowModal()
{
    Show(true);
    modal_running_ = true;
    modal_ret_ = wxID_CANCEL;
    plat::dialog_pump_until(modal_running_);
    modal_running_ = false;
    return modal_ret_;
}

void wxDialog::EndModal(int retCode)
{
    modal_ret_ = retCode;
    modal_running_ = false;
    Show(false);
    plat::core_wake();
}

wxPopupWindow::wxPopupWindow(wxWindow* parent, int flags)
    : wxWindow(parent ? wxGetTopLevelParent(parent) : parent, wxID_ANY,
                wxDefaultPosition, wxDefaultSize, flags, wxString())
{
    // 浮层可聚焦（菜单吃键盘），且始终画在兄弟窗口之上（paint_one 按子窗口顺序
    // 绘制，最后加入的子窗口在最上层；命中测试同样从后往前找）。
    can_focus_ = true;
    if (impl_) impl_->overlay = true;
}

void wxPopupTransientWindow::Popup(wxWindow* focus)
{
    (void)focus;
    Show(true);
}

void wxPopupTransientWindow::Dismiss() { Show(false); }

// ===========================================================================
// 键盘映射
// ===========================================================================
static int map_keycode(SDL_Keycode k)
{
    if (k >= 'a' && k <= 'z') return 'A' + (k - 'a');
    if (k >= 'A' && k <= 'Z') return k;
    if (k >= '0' && k <= '9') return static_cast<int>(k);
    switch (k) {
        case SDLK_BACKSPACE: return WXK_BACK;
        case SDLK_TAB: return WXK_TAB;
        case SDLK_RETURN: return WXK_RETURN;
        case SDLK_ESCAPE: return WXK_ESCAPE;
        case SDLK_SPACE: return WXK_SPACE;
        case SDLK_DELETE: return WXK_DELETE;
        case SDLK_LEFT: return WXK_LEFT;
        case SDLK_RIGHT: return WXK_RIGHT;
        case SDLK_UP: return WXK_UP;
        case SDLK_DOWN: return WXK_DOWN;
        case SDLK_HOME: return WXK_HOME;
        case SDLK_END: return WXK_END;
        case SDLK_INSERT: return WXK_INSERT;
        case SDLK_PAGEUP: return WXK_PAGEUP;
        case SDLK_PAGEDOWN: return WXK_PAGEDOWN;
        case SDLK_KP_0: return WXK_NUMPAD0;
        case SDLK_KP_1: return WXK_NUMPAD1;
        case SDLK_KP_2: return WXK_NUMPAD2;
        case SDLK_KP_3: return WXK_NUMPAD3;
        case SDLK_KP_4: return WXK_NUMPAD4;
        case SDLK_KP_5: return WXK_NUMPAD5;
        case SDLK_KP_6: return WXK_NUMPAD6;
        case SDLK_KP_7: return WXK_NUMPAD7;
        case SDLK_KP_8: return WXK_NUMPAD8;
        case SDLK_KP_9: return WXK_NUMPAD9;
        case SDLK_KP_ENTER: return WXK_NUMPAD_ENTER;
        case SDLK_F1: return WXK_F1;
        case SDLK_F2: return WXK_F2;
        case SDLK_F3: return WXK_F3;
        case SDLK_F4: return WXK_F4;
        case SDLK_F5: return WXK_F5;
        case SDLK_F6: return WXK_F6;
        case SDLK_F7: return WXK_F7;
        case SDLK_F8: return WXK_F8;
        case SDLK_F9: return WXK_F9;
        case SDLK_F10: return WXK_F10;
        case SDLK_F11: return WXK_F11;
        case SDLK_F12: return WXK_F12;
        case SDLK_LSHIFT: case SDLK_RSHIFT: return WXK_SHIFT;
        case SDLK_LCTRL: case SDLK_RCTRL: return WXK_CONTROL;
        case SDLK_LALT: case SDLK_RALT: return WXK_ALT;
        case SDLK_PERIOD: return '.';
        case SDLK_COMMA: return ',';
        case SDLK_SEMICOLON: return ';';
        case SDLK_SLASH: return '/';
        case SDLK_BACKSLASH: return '\\';
        case SDLK_LEFTBRACKET: return '[';
        case SDLK_RIGHTBRACKET: return ']';
        case SDLK_MINUS: return '-';
        case SDLK_EQUALS: return '=';
        case SDLK_APOSTROPHE: return '\'';
        case SDLK_GRAVE: return '`';
        default: return WXK_NONE;
    }
}

static int mod_flags(Uint16 mod)
{
    int f = 0;
    if (mod & SDL_KMOD_CTRL) f |= wxMouseEvent::FL_CTRL;
    if (mod & SDL_KMOD_SHIFT) f |= wxMouseEvent::FL_SHIFT;
    if (mod & SDL_KMOD_ALT) f |= wxMouseEvent::FL_ALT;
    if (mod & SDL_KMOD_GUI) f |= wxMouseEvent::FL_META;
    return f;
}

// ===========================================================================
// SDL 事件 → wx 事件
// ===========================================================================
static bool accel_match(const wxAcceleratorEntry& e, int code, int flags)
{
    if (e.keyCode_ != code) return false;
    // 修饰键需精确匹配：Ctrl+F 不应吞掉 Ctrl+Shift+F 等组合。
    if (((e.flags_ & wxACCEL_CTRL) != 0) != ((flags & wxMouseEvent::FL_CTRL) != 0)) return false;
    if (((e.flags_ & wxACCEL_SHIFT) != 0) != ((flags & wxMouseEvent::FL_SHIFT) != 0)) return false;
    if (((e.flags_ & wxACCEL_ALT) != 0) != ((flags & wxMouseEvent::FL_ALT) != 0)) return false;
    return true;
}

static wxWindow* key_target()
{
    if (g_focus && is_alive(g_focus)) return g_focus;
    if (g_active && is_alive(g_active)) return g_active;
    for (SrTop* t : g_tops) {
        if (t->win && is_alive(t->win) && toplevel_shown(t) &&
            !dynamic_cast<wxPopupWindow*>(t->win))
            return t->win;
    }
    return nullptr;
}

static void dispatch_key_down(int code, int flags, Uint32 windowID, bool autoRepeat = false)
{
    (void)windowID;
    wxWindow* target = key_target();
    if (!target) return;

    // 1) CHAR_HOOK（全局 filter 在 ProcessEvent 内先行）
    const int flagsWithRepeat = autoRepeat ? (flags | kKeyFlagAutoRepeat) : flags;
    wxKeyEvent hook(wxEVT_CHAR_HOOK, code);
    hook.m_flags = flagsWithRepeat;
    hook.SetEventObject(target);
    target->ProcessEvent(hook);
    if (!hook.GetSkipped()) return;

    // 2) 加速键表（匹配则派发菜单命令）
    SrTop* t = top_of(target);
    if (t) {
        for (const wxAcceleratorEntry& e : t->accel.entries_) {
            if (!accel_match(e, code, flags)) continue;
            wxCommandEvent cmd(wxEVT_MENU, e.cmd_);
            cmd.SetEventObject(t->win);
            if (t->win->ProcessEvent(cmd)) return;
        }
    }

    // 3) KEY_DOWN（沿焦点链传播）
    wxKeyEvent kd(wxEVT_KEY_DOWN, code);
    kd.m_flags = flagsWithRepeat;
    kd.SetEventObject(target);
    target->ProcessEvent(kd);
}

static void dispatch_key_up(int code, int flags)
{
    wxWindow* target = key_target();
    if (!target) return;
    wxKeyEvent ku(wxEVT_KEY_UP, code);
    ku.m_flags = flags;
    ku.SetEventObject(target);
    target->ProcessEvent(ku);
}

// 鼠标点击双击判定
static Uint32 g_last_click_ms = 0;
static int g_last_click_x = 0, g_last_click_y = 0;
static bool g_last_click_valid = false;

static void dispatch_mouse(SrTop* t, wxEventType type, int x, int y, int flags,
                              int clickCount, int wheelRot)
{
    (void)wheelRot;
    if (!t || !t->win) return;
    if (type == wxEVT_LEFT_UP && g_swallow_left_up) {
        g_swallow_left_up = false;
        return;
    }
    if (type == wxEVT_LEFT_DOWN) g_swallow_left_up = false;
    wxWindow* target = hit_test(t->win, x, y);
    if (!target) return;
    // wx 事件坐标是“接收窗口客户区”坐标（不是顶层窗口坐标）。
    wxPoint local;
    if (g_capture && is_alive(g_capture)) {
        target = g_capture;
        const wxPoint top = toplevel_client_of_screen(t);
        local = target->ScreenToClient(wxPoint(top.x + x, top.y + y));
    } else {
        local = point_in(target, wxPoint(x, y));
    }
    wxMouseEvent ev(type);
    ev.m_x = local.x;
    ev.m_y = local.y;
    ev.m_wheelDelta = 120;
    ev.m_clickCount = clickCount;
    ev.set_flags(flags);
    ev.SetEventObject(target);
    if (type == wxEVT_LEFT_DOWN || type == wxEVT_LEFT_UP) {
        imgchain_log("plat_mouse", "type=%s top=%p hit=%p local=%d,%d topxy=%d,%d capture=%p",
                     type == wxEVT_LEFT_DOWN ? "DOWN" : "UP", (void*)t->win, (void*)target,
                     local.x, local.y, x, y, (void*)g_capture);
    }

    std::weak_ptr<int> alive = target->m_alive;
    target->ProcessEvent(ev);
    if (alive.expired()) {
        if (type == wxEVT_LEFT_DOWN || type == wxEVT_LEFT_DCLICK)
            g_swallow_left_up = true;
        return;
    }

    // 左键按下设置焦点 + 惯例处理（TextCtrl 光标定位）
    if (type == wxEVT_LEFT_DOWN) {
        wxWindow* f = g_capture && is_alive(g_capture) ? g_capture : target;
        if (f->AcceptsFocus()) f->SetFocus();
        if (is_alive(target)) {
            if (auto* tc = wxDynamicCast(target, wxTextCtrl)) {
                const int anchor = tc->sel_;
                text_click(tc, local.x);
                if (flags & wxMouseEvent::FL_SHIFT) {
                    const int pos = tc->ins_;
                    tc->sel_ = anchor;
                    tc->ins_ = pos;
                    tc->Refresh(false);
                } else {
                    tc->CaptureMouse();
                }
            }
        }
    }
    // 文本控件拖选：按住左键移动时保持按下处锚点，仅移动插入点。
    if (type == wxEVT_MOTION && (flags & wxMouseEvent::FL_LEFT_DOWN) &&
        g_capture && is_alive(g_capture)) {
        if (auto* tc = wxDynamicCast(g_capture, wxTextCtrl)) {
            const int idx = text_index_at(tc, local.x);
            if (idx != tc->ins_) {
                tc->ins_ = idx;
                tc->Refresh(false);
            }
        }
    }
    if (type == wxEVT_LEFT_UP && g_capture && is_alive(g_capture)) {
        if (wxDynamicCast(g_capture, wxTextCtrl)) g_capture->ReleaseMouse();
    }
}

// SIMP-38 取证：按平台真实命中测试派发一次左键（canvas 客户区 DIP 坐标）。
// 与真实鼠标只差「SDL 事件解析」这一层，因此能回答「事件落到哪个窗口」。
void plat::probe_click_at(void* canvas, int cx, int cy)
{
    wxWindow* w = static_cast<wxWindow*>(canvas);
    SrTop* t = w ? top_of(w) : nullptr;
    if (!t) {
        imgchain_log("probe_click", "reason=no-top canvas=%p", canvas);
        return;
    }
    int ox = 0, oy = 0;
    window_abs_logical(w, t, ox, oy);
    const int x = ox + cx, y = oy + cy;
    imgchain_log("probe_click", "canvas=%p abs=%d,%d at=%d,%d hit=%p", canvas, ox, oy, x, y,
                 (void*)hit_test(t->win, x, y));
    dispatch_mouse(t, wxEVT_MOTION, x, y, wxMouseEvent::FL_MOTION, 1, 0);
    dispatch_mouse(t, wxEVT_LEFT_DOWN, x, y, 0, 1, 0);
    dispatch_mouse(t, wxEVT_LEFT_UP, x, y, 0, 1, 0);
}

void plat::probe_dclick_at(void* canvas, int cx, int cy)
{
    wxWindow* w = static_cast<wxWindow*>(canvas);
    SrTop* t = w ? top_of(w) : nullptr;
    if (!t) {
        imgchain_log("probe_dclick", "reason=no-top canvas=%p", canvas);
        return;
    }
    int ox = 0, oy = 0;
    window_abs_logical(w, t, ox, oy);
    const int x = ox + cx, y = oy + cy;
    imgchain_log("probe_dclick", "canvas=%p at=%d,%d hit=%p", canvas, x, y,
                 (void*)hit_test(t->win, x, y));
    // 真实次序（handle_mouse 在第二次按下时先派 DCLICK 再派 DOWN）：DOWN/UP/DCLICK/DOWN/UP。
    dispatch_mouse(t, wxEVT_MOTION, x, y, wxMouseEvent::FL_MOTION, 1, 0);
    dispatch_mouse(t, wxEVT_LEFT_DOWN, x, y, 0, 1, 0);
    dispatch_mouse(t, wxEVT_LEFT_UP, x, y, 0, 1, 0);
    dispatch_mouse(t, wxEVT_LEFT_DCLICK, x, y, 0, 2, 0);
    dispatch_mouse(t, wxEVT_LEFT_DOWN, x, y, 0, 2, 0);
    dispatch_mouse(t, wxEVT_LEFT_UP, x, y, 0, 2, 0);
}

void plat::probe_drag_at(void* canvas, int x1, int y1, int x2, int y2, int steps)
{
    wxWindow* w = static_cast<wxWindow*>(canvas);
    SrTop* t = w ? top_of(w) : nullptr;
    if (!t) {
        imgchain_log("probe_drag", "reason=no-top canvas=%p", canvas);
        return;
    }
    if (steps < 1) steps = 1;
    int ox = 0, oy = 0;
    window_abs_logical(w, t, ox, oy);
    const int ax1 = ox + x1, ay1 = oy + y1;
    const int ax2 = ox + x2, ay2 = oy + y2;
    imgchain_log("probe_drag", "canvas=%p from=%d,%d to=%d,%d steps=%d hit=%p", canvas, ax1, ay1,
                 ax2, ay2, steps, (void*)hit_test(t->win, ax1, ay1));
    dispatch_mouse(t, wxEVT_MOTION, ax1, ay1, wxMouseEvent::FL_MOTION, 1, 0);
    dispatch_mouse(t, wxEVT_LEFT_DOWN, ax1, ay1, 0, 1, 0);
    for (int i = 1; i <= steps; ++i) {
        const int x = ax1 + (ax2 - ax1) * i / steps;
        const int y = ay1 + (ay2 - ay1) * i / steps;
        dispatch_mouse(t, wxEVT_MOTION, x, y,
                       wxMouseEvent::FL_MOTION | wxMouseEvent::FL_LEFT_DOWN, 1, 0);
    }
    dispatch_mouse(t, wxEVT_LEFT_UP, ax2, ay2, 0, 1, 0);
}

static void handle_motion(SrTop* t, const SDL_Event& e)
{
    const double sc = top_scale(t);
    const int x = static_cast<int>(std::lround(e.motion.x / sc));
    const int y = static_cast<int>(std::lround(e.motion.y / sc));
    int flags = wxMouseEvent::FL_MOTION | mod_flags(SDL_GetModState());
    if (e.motion.state & SDL_BUTTON_MASK(1)) flags |= wxMouseEvent::FL_LEFT_DOWN;
    if (e.motion.state & SDL_BUTTON_MASK(3)) flags |= wxMouseEvent::FL_RIGHT_DOWN;
    if (e.motion.state & SDL_BUTTON_MASK(2)) flags |= wxMouseEvent::FL_MIDDLE_DOWN;

    // ENTER / LEAVE（无捕获时按命中窗口切换）
    if (!g_capture) {
        wxWindow* hit = hit_test(t->win, x, y);
        if (hit != g_hover) {
            if (g_hover && is_alive(g_hover)) {
                wxMouseEvent lv(wxEVT_LEAVE_WINDOW);
                lv.set_flags(wxMouseEvent::FL_MOTION);
                lv.SetEventObject(g_hover);
                g_hover->ProcessEvent(lv);
            }
            g_hover = hit;
            if (hit && is_alive(hit)) {
                wxMouseEvent en(wxEVT_ENTER_WINDOW);
                en.set_flags(wxMouseEvent::FL_MOTION);
                en.SetEventObject(hit);
                wxPoint p = point_in(hit, wxPoint(x, y));
                en.m_x = p.x;
                en.m_y = p.y;
                hit->ProcessEvent(en);
                apply_cursor(hit);
            }
        }
    }
    dispatch_mouse(t, wxEVT_MOTION, x, y, flags, 0, 0);
}

static bool is_dclick(int x, int y)
{
    const Uint32 now = SDL_GetTicks();
    const bool ok = g_last_click_valid && now - g_last_click_ms < 400 &&
                    std::abs(x - g_last_click_x) < 5 && std::abs(y - g_last_click_y) < 5;
    g_last_click_ms = now;
    g_last_click_x = x;
    g_last_click_y = y;
    g_last_click_valid = true;
    return ok;
}

static void handle_button(SrTop* t, const SDL_Event& e)
{
    const double sc0 = top_scale(t);
    const int x = static_cast<int>(std::lround(e.button.x / sc0));
    const int y = static_cast<int>(std::lround(e.button.y / sc0));
    const bool down = e.button.down;
    int flags = mod_flags(SDL_GetModState());
    switch (e.button.button) {
        case 1: flags |= down ? wxMouseEvent::FL_LEFT_DOWN : wxMouseEvent::FL_LEFT_UP; break;
        case 2: flags |= down ? wxMouseEvent::FL_MIDDLE_DOWN : wxMouseEvent::FL_MIDDLE_UP; break;
        case 3: flags |= down ? wxMouseEvent::FL_RIGHT_DOWN : wxMouseEvent::FL_RIGHT_UP; break;
        default: break;
    }
    // wx 的真实顺序是 DOWN → UP → DCLICK → UP：双击的第二下必须**先**派发 DOWN 再派发
    // DCLICK。旧顺序（DCLICK→DOWN）让 app 层「双击后那次抬起别清选区」的例外在随后的
    // DOWN 里被复位，抬起照旧 clear_selection —— 用户看到的就是「双击选词闪一下就没」。
    const bool dclick = (down && e.button.button == 1) && is_dclick(x, y);
    wxEventType type = wxEVT_NULL;
    switch (e.button.button) {
        case 1: type = down ? wxEVT_LEFT_DOWN : wxEVT_LEFT_UP; break;
        case 2: type = down ? wxEVT_MIDDLE_DOWN : wxEVT_MIDDLE_UP; break;
        case 3: type = down ? wxEVT_RIGHT_DOWN : wxEVT_RIGHT_UP; break;
        default: return;
    }
    // 双击的第二下带上 clickCount=2：app 层据此不再把「双击例外」当新单击复位。
    dispatch_mouse(t, type, x, y, flags, dclick ? 2 : 0, 0);
    if (dclick) dispatch_mouse(t, wxEVT_LEFT_DCLICK, x, y, flags, 2, 0);
    // 右键抬起补发 CONTEXT_MENU
    if (!down && e.button.button == 3) {
        wxWindow* target = hit_test(t->win, x, y);
        if (target) {
            const wxPoint local = point_in(target, wxPoint(x, y));
            wxContextMenuEvent ce(wxEVT_CONTEXT_MENU, target->GetId());
            // wxContextMenuEvent::GetPosition() 为屏幕坐标（TocListView 会 ScreenToClient）。
            ce.SetPosition(target->ClientToScreen(local));
            ce.SetEventObject(target);
            target->ProcessEvent(ce);
        }
    }
}

static void handle_wheel(SrTop* t, const SDL_Event& e)
{
    const double scw = top_scale(t);
    // SDL3：e.wheel.x/y 是滚轮增量（±1/格），鼠标坐标在 mouse_x/mouse_y。
    // 旧代码把增量当坐标，滚轮事件恒落在客户区左上角，阅读区收不到滚动。
    int x = static_cast<int>(std::lround(e.wheel.mouse_x / scw));
    int y = static_cast<int>(std::lround(e.wheel.mouse_y / scw));
    if (e.wheel.mouse_x == 0 && e.wheel.mouse_y == 0) {
        float gx = 0, gy = 0;
        SDL_GetGlobalMouseState(&gx, &gy);
        int wx = 0, wy = 0;
        SDL_GetWindowPosition(t->sdl, &wx, &wy);
        x = static_cast<int>(std::lround((gx - wx) / scw));
        y = static_cast<int>(std::lround((gy - wy) / scw));
    }
    int flags = mod_flags(SDL_GetModState());
    const int rot = static_cast<int>(std::lround(e.wheel.y * 120.0f));
    wxWindow* target = hit_test(t->win, x, y);
    if (!target) return;
    wxPoint p = point_in(target, wxPoint(x, y));
    wxMouseEvent ev(wxEVT_MOUSEWHEEL);
    ev.m_x = p.x;
    ev.m_y = p.y;
    ev.m_wheelRotation = rot;
    ev.m_wheelDelta = 120;
    ev.set_flags(flags);
    ev.SetEventObject(target);
    target->ProcessEvent(ev);
}

// 提交（或取消）组字：把 TEXT_EDITING 的串写进控件的预编辑状态。
// start/length 是 UTF-8 字节偏移，这里转成字符下标（wxString 按字符索引）。
static int utf8_byte_to_char_index(const std::string& s, int bytePos)
{
    if (bytePos <= 0) return 0;
    int chars = 0;
    const int n = static_cast<int>(s.size());
    for (int i = 0; i < bytePos && i < n; ++i) {
        if ((static_cast<unsigned char>(s[static_cast<size_t>(i)]) & 0xC0) != 0x80) ++chars;
    }
    return chars;
}

void plat::apply_text_editing(wxWindow* target, const char* utf8, int start, int length)
{
    if (!target || !is_alive(target)) return;
    auto* tc = wxDynamicCast(target, wxTextCtrl);
    if (!tc) return;   // 目前只有文本控件支持组字绘制
    const std::string text = utf8 ? utf8 : "";
    if (text.empty()) {          // ESC 取消组字：SDL 发空串
        tc->ClearPreedit();
        return;
    }
    const wxString pre = wxString::FromUTF8(text);
    // SDL 用 -1 表示「未给出组字光标」，此时跟到串尾；length 是选中长度，不影响光标起点。
    const int preeditCaret = (start < 0) ? static_cast<int>(pre.length())
                                         : utf8_byte_to_char_index(text, start);
    (void)length;
    tc->SetPreedit(pre, preeditCaret);
}

static void handle_text_editing(const SDL_Event& e)
{
    plat::apply_text_editing(key_target(), e.edit.text, static_cast<int>(e.edit.start),
                             static_cast<int>(e.edit.length));
}

// 提交文本进文本控件：先清预编辑再写入。顺序反过来（先写后清）不会重复插入，
// 但先清可以让宿主只重绘一次，也避免「提交后屏幕上还残留一行下划线」的中间帧。
static void commit_into_text_ctrl(wxTextCtrl* tc, const wxString& text)
{
    if (!tc) return;
    tc->ClearPreedit();
    if (!text.empty()) tc->WriteText(text);
    else tc->Refresh(false);
}

void wxInjectTextEditing(wxTextCtrl* tc, const wxString& preedit, int caret)
{
    if (!tc) return;
    if (preedit.empty()) {
        tc->ClearPreedit();
        return;
    }
    const std::wstring w = preedit.wstr();
    const size_t cut = static_cast<size_t>(std::clamp(caret, 0, static_cast<int>(w.size())));
    const std::string prefix = plat::wide_to_utf8(w.substr(0, cut));
    const std::string all = plat::wide_to_utf8(w);
    // 与 SDL 事件同一条换算路径：给的是 UTF-8 字节偏移。
    plat::apply_text_editing(tc, all.c_str(), static_cast<int>(prefix.size()), 0);
}

void wxInjectTextCommit(wxTextCtrl* tc, const wxString& text) { commit_into_text_ctrl(tc, text); }

static void handle_text_input(const SDL_Event& e)
{
    const char* text = e.text.text;
    if (!text || !text[0]) return;
    wxWindow* target = key_target();
    if (!target) return;
    if (auto* tc = wxDynamicCast(target, wxTextCtrl)) {
        commit_into_text_ctrl(tc, wxString::FromUTF8(text));
        return;
    }
    // 非 TextCtrl：逐字符派发 wxEVT_CHAR（HtmlPanel 等）
    const std::wstring w = plat::utf8_to_wide(std::string(text));
    for (wchar_t ch : w) {
        wxKeyEvent ce(wxEVT_CHAR);
        ce.m_unicodeKey = wxUniChar(ch);
        ce.SetEventObject(target);
        target->ProcessEvent(ce);
        if (!is_alive(target)) return;
    }
}

static void handle_drop(SrTop* t, const SDL_Event& e)
{
    if (!t || !t->win || !e.drop.data) return;
    const double scd = top_scale(t);
    int x = static_cast<int>(std::lround(e.drop.x / scd));
    int y = static_cast<int>(std::lround(e.drop.y / scd));
    if (e.drop.x == 0 && e.drop.y == 0) {
        // Windows WM_DROPFILES 不带落点坐标（SDL 填 0,0）；用当前全局鼠标位置换算。
        float gx = 0, gy = 0;
        SDL_GetGlobalMouseState(&gx, &gy);
        int wx = 0, wy = 0;
        SDL_GetWindowPosition(t->sdl, &wx, &wy);
        x = static_cast<int>(std::lround((gx - wx) / scd));
        y = static_cast<int>(std::lround((gy - wy) / scd));
    }
    wxWindow* target = hit_test(t->win, x, y);
    for (wxWindow* w = target; w; w = w->parent_) {
        if (w->GetDropTarget()) {
            wxArrayString files;
            files.Add(wxString::FromUTF8(e.drop.data));
            const wxPoint p = point_in(w, wxPoint(x, y));
            w->GetDropTarget()->OnDropFiles(p.x, p.y, files);
            return;
        }
    }
}

// 弹层是独立 SDL 顶层窗（wxPopupWindow）：主窗最小化/隐藏/关闭时必须一起收起来，
// 否则它会留在桌面上。
static bool is_popup_window(wxWindow* w)
{
    return w && dynamic_cast<wxPopupWindow*>(w) != nullptr;
}

static void hide_popup_tops()
{
    // 先给非弹层顶层窗补一次失活事件：宿主菜单层（UiMenuPopup）据此走正常关闭链，
    // 键盘过滤器/焦点一并复位；随后兜底把仍可见的弹层 SDL 窗口隐藏，避免残留桌面。
    for (SrTop* t : g_tops) {
        if (!t || !t->sdl || !t->win || !is_alive(t->win)) continue;
        if (is_popup_window(t->win)) continue;
        wxActivateEvent ev(wxEVT_ACTIVATE, false, t->win->GetId());
        ev.SetEventObject(t->win);
        t->win->ProcessEvent(ev);
    }
    for (SrTop* t : g_tops) {
        if (!t || !t->sdl || !t->win) continue;
        if (!is_popup_window(t->win)) continue;
        SDL_HideWindow(t->sdl);
    }
}

// 用户拖拽/最大化/跨显示器 DPI 变化导致 SDL 尺寸变化后，同步顶层逻辑矩形；
// 否则 paint_one 仍按旧尺寸裁剪，新暴露区域不会被绘制。
static void after_geometry_change(SrTop* t)
{
    if (!t || !t->win || !is_alive(t->win)) return;
    const wxSize sz = t->win->GetSize();
    t->win->impl_->rect.width = sz.x;
    t->win->impl_->rect.height = sz.y;
    wxSizeEvent ev(sz, t->win->GetId());
    ev.SetEventObject(t->win);
    t->win->ProcessEvent(ev);
    t->win->Layout();
    mark_top_full(t);
    plat::core_wake();
}

void plat::apply_ui_scale(double scale)
{
    // 语义与 Windows 缩放一致：**窗口的 DIP 尺寸保持不变**，物理像素按新倍率放大/缩小；
    // 物理尺寸超出显示器可用区域时按可用区域收敛（收敛后 DIP 视口变小，版心可能需要
    // 「适应窗口」或横向平移）。这样字号设置值不变、版式不因缩放而重排。
    struct PendingScale {
        SrTop* top = nullptr;
        int dip_w = 0;
        int dip_h = 0;
    };
    std::vector<PendingScale> pending;
    pending.reserve(g_tops.size());
    for (SrTop* t : g_tops) {
        if (!t || !t->sdl || !t->win || !is_alive(t->win)) continue;
        const wxSize sz = t->win->GetSize();   // 旧倍率下的 DIP 尺寸
        if (sz.x <= 0 || sz.y <= 0) continue;
        pending.push_back(PendingScale{ t, sz.x, sz.y });
    }
    plat::set_ui_scale(scale);
    for (const PendingScale& p : pending) {
        const double s = top_scale(p.top);
        int pw = std::max(1, static_cast<int>(std::lround(p.dip_w * s)));
        int ph = std::max(1, static_cast<int>(std::lround(p.dip_h * s)));
        int wx0 = 0, wy0 = 0;
        SDL_GetWindowPosition(p.top->sdl, &wx0, &wy0);
        SDL_Point probe{ wx0 + 16, wy0 + 16 };
        SDL_DisplayID did = SDL_GetDisplayForPoint(&probe);
        if (!did) did = SDL_GetPrimaryDisplay();
        SDL_Rect usable{};
        if (did && SDL_GetDisplayUsableBounds(did, &usable)) {
            pw = std::min(pw, std::max(320, usable.w - 40));
            ph = std::min(ph, std::max(240, usable.h - 40));
        }
        SDL_SetWindowSize(p.top->sdl, pw, ph);
        p.top->scale = s;
        after_geometry_change(p.top);   // 重算 DIP 矩形 + 下发 size 事件（布局/画布重算）
        mark_top_full(p.top);
    }
    plat::core_wake();
}

void plat::window_handle_sdl_event(const SDL_Event& e)
{
    switch (e.type) {
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED: {
            // 关窗：先收起弹层（菜单）再走关闭流程，避免残留顶层窗。
            if (SrTop* t = top_by_sdl_id(e.window.windowID)) {
                if (t->win && is_alive(t->win) && !is_popup_window(t->win)) hide_popup_tops();
            }
            if (SrTop* t = top_by_sdl_id(e.window.windowID)) {
                if (t->win && is_alive(t->win)) t->win->try_close(false);
            }
            break;
        }
        case SDL_EVENT_WINDOW_RESIZED: {
            if (SrTop* t = top_by_sdl_id(e.window.windowID)) {
                after_geometry_change(t);
            }
            break;
        }
        case SDL_EVENT_WINDOW_MAXIMIZED:
        case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED: {
            if (SrTop* t = top_by_sdl_id(e.window.windowID)) {
                t->maximized = e.type == SDL_EVENT_WINDOW_MAXIMIZED ? true : t->maximized;
                after_geometry_change(t);
            }
            break;
        case SDL_EVENT_WINDOW_HIDDEN: {
            // 主窗隐藏（最小化到托盘/切走）：弹层随之收起，别留在桌面上。
            if (SrTop* t = top_by_sdl_id(e.window.windowID)) {
                if (t->win && is_alive(t->win) && !is_popup_window(t->win)) hide_popup_tops();
            }
            break;
        }
        }
        case SDL_EVENT_WINDOW_SHOWN:
        case SDL_EVENT_WINDOW_EXPOSED: {
            if (SrTop* t = top_by_sdl_id(e.window.windowID)) {
                mark_top_full(t);
                plat::core_wake();
            }
            break;
        }
        case SDL_EVENT_WINDOW_FOCUS_GAINED: {
            if (SrTop* t = top_by_sdl_id(e.window.windowID)) {
                if (t->win && is_alive(t->win)) {
                    g_active = t->win;
                    wxActivateEvent ev(wxEVT_ACTIVATE, true, t->win->GetId());
                    ev.SetEventObject(t->win);
                    t->win->ProcessEvent(ev);
                    // 焦点按顶层窗口分别记忆：从设置/统计窗切回主窗时，
                    // 全局 g_focus 若仍指向旧顶层的子窗，键盘和输入法会继续
                    // 送往旧窗口（主窗快捷键失效、文本输入串窗）。
                    SrTop* cur = g_focus ? top_of(g_focus) : nullptr;
                    const bool popupFocus = g_focus && is_alive(g_focus) &&
                                            dynamic_cast<wxPopupWindow*>(g_focus) &&
                                            g_focus->IsShown();
                    if (cur != t && !popupFocus) {
                        wxWindow* want = (t->focus && is_alive(t->focus) &&
                                          !dynamic_cast<wxPopupWindow*>(t->focus) &&
                                          t->focus->IsShownOnScreen())
                                             ? t->focus
                                             : t->win;
                        want->SetFocus();
                    }
                }
            }
            break;
        }
        case SDL_EVENT_WINDOW_FOCUS_LOST: {
            if (SrTop* t = top_by_sdl_id(e.window.windowID)) {
                if (t->win && is_alive(t->win)) {
                    wxActivateEvent ev(wxEVT_ACTIVATE, false, t->win->GetId());
                    ev.SetEventObject(t->win);
                    t->win->ProcessEvent(ev);
                }
            }
            break;
        }
        case SDL_EVENT_WINDOW_MINIMIZED:
        case SDL_EVENT_WINDOW_RESTORED: {
            if (SrTop* t = top_by_sdl_id(e.window.windowID)) {
                if (t->win && is_alive(t->win)) {
                    const bool iconized = e.type == SDL_EVENT_WINDOW_MINIMIZED;
                    // 主窗最小化：弹层（wxPopupWindow 顶层窗）不能单独留在桌面上。
                    if (iconized) hide_popup_tops();
                    if (!iconized) {
                        t->maximized = (SDL_GetWindowFlags(t->sdl) & SDL_WINDOW_MAXIMIZED) != 0;
                        mark_top_full(t);
                        plat::core_wake();
                    }
                    wxIconizeEvent ev(t->win->GetId(), iconized);
                    ev.SetEventObject(t->win);
                    t->win->ProcessEvent(ev);
                }
            }
            break;
        }
        case SDL_EVENT_MOUSE_MOTION:
            if (SrTop* t = top_by_sdl_id(e.motion.windowID)) handle_motion(t, e);
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (SrTop* t = top_by_sdl_id(e.button.windowID)) handle_button(t, e);
            break;
        case SDL_EVENT_MOUSE_WHEEL:
            if (SrTop* t = top_by_sdl_id(e.wheel.windowID)) handle_wheel(t, e);
            break;
        case SDL_EVENT_KEY_DOWN:
            dispatch_key_down(map_keycode(e.key.key), mod_flags(e.key.mod),
                                 e.key.windowID, e.key.repeat);
            break;
        case SDL_EVENT_KEY_UP:
            dispatch_key_up(map_keycode(e.key.key), mod_flags(e.key.mod));
            break;
        case SDL_EVENT_TEXT_INPUT:
            handle_text_input(e);
            break;
        case SDL_EVENT_TEXT_EDITING:
            handle_text_editing(e);
            break;
        case SDL_EVENT_DROP_FILE:
            if (SrTop* t = top_by_sdl_id(e.drop.windowID)) handle_drop(t, e);
            break;
        default:
            break;
    }
}

// ===========================================================================
// 事件泵 / 生命周期
// ===========================================================================
static void pump_slice(int waitMs)
{
    plat::drain_call_after();
    plat::timers_fire_due();
    plat::paint_dirty_toplevels();
    plat::flush_deferred_delete();
    SDL_Event e;
    bool got = false;
    if (waitMs >= 0) got = SDL_WaitEventTimeout(&e, waitMs);
    else got = SDL_WaitEvent(&e);
    if (!got) return;
    if (e.type == SDL_EVENT_QUIT) return;
    if (!plat::wake_event(e)) plat::window_handle_sdl_event(e);
    while (SDL_PollEvent(&e)) {
        if (e.type == SDL_EVENT_QUIT) continue;
        if (plat::wake_event(e)) continue;
        plat::window_handle_sdl_event(e);
    }
}

bool plat::dialog_pump_until(bool& done)
{
    while (done) {
        pump_slice(30);
    }
    return true;
}

void plat::flush_deferred_delete()
{
    while (!g_deferred_delete.empty()) {
        wxWindow* w = g_deferred_delete.back();
        g_deferred_delete.pop_back();
        if (is_alive(w)) w->Destroy();
    }
}

void plat::schedule_deferred_delete(wxWindow* w)
{
    if (w) g_deferred_delete.push_back(w);
}

wxWindow* plat::focus_window() { return g_focus; }

bool plat::has_toplevel_frames()
{
    for (SrTop* t : g_tops) {
        if (!t->win) continue;
        if (dynamic_cast<wxPopupWindow*>(t->win)) continue;
        return true;
    }
    return false;
}

SDL_Window* plat::sdl_window_of(wxWindow* w)
{
    SrTop* t = top_of(w);
    return t ? t->sdl : nullptr;
}

bool wxFrame::IsFullScreen() const
{
    // 回退态（去边框 + 最大化）也是「对用户而言的全屏」：否则 chrome 侧会在回退时
    // 把菜单栏又画回来，回退等于没生效。
    SrTop* t = top_of(const_cast<wxFrame*>(this));
    if (t && t->softFullscreen) return true;
    SDL_Window* sdl = plat::sdl_window_of(const_cast<wxFrame*>(this));
    return sdl && (SDL_GetWindowFlags(sdl) & SDL_WINDOW_FULLSCREEN) != 0;
}

// 尸检探针：把「平台层眼里的窗口状态」写成一行，供 20 轮全屏切换验收逐轮比对。
// 存在的理由：`ShowFullScreen` 曾长期恒 false，调用方那条恢复路径从没执行过，
// 于是「看起来切了」和「真的切了」在日志里无法区分。
std::string plat::window_probe_state()
{
    wxWindow* top = g_tops.empty() ? nullptr : g_tops.front()->win;
    SDL_Window* sdl = top ? plat::sdl_window_of(top) : nullptr;
    std::string out = "flags=";
    if (!sdl) {
        out += "none";
    } else {
        char buf[24];
        std::snprintf(buf, sizeof(buf), "0x%08x", static_cast<unsigned>(SDL_GetWindowFlags(sdl)));
        out += buf;
    }
    int cw = 0, chh = 0;
    if (top) { const wxSize sz = top->GetClientSize(); cw = sz.x; chh = sz.y; }
    char tail[128];
    std::snprintf(tail, sizeof(tail), " tops=%d client=%dx%d dpi=%.3f fs=%d",
                  static_cast<int>(g_tops.size()), cw, chh,
                  plat::ui_scale_factor(), (sdl && (SDL_GetWindowFlags(sdl) & SDL_WINDOW_FULLSCREEN)) ? 1 : 0);
    return out + tail;
}

void plat::window_init() {}

void plat::window_shutdown()
{
    // 不能对 g_tops 拍快照：销毁一棵窗口树会连带析构挂在它下面的层级窗
    // （弹层 / 嵌套 frame），它们的 SrTop 会由 destroy_top_state 一并从 g_tops
    // 删除并释放。拿旧快照继续 delete 已释放的 SrTop、再 SDL_DestroyWindow
    // 它的 sdl，就是退出期堆损坏（0xC0000374）的来源。循环看实时的 g_tops。
    while (!g_tops.empty()) {
        SrTop* t = g_tops.back();
        g_tops.pop_back();
        wxWindow* w = t->win;
        t->win = nullptr;
        if (w && is_alive(w)) {
            // 直接释放窗口对象（不再走事件派发）。
            // 先把 impl_->top 置空，让 w 的析构不去动已经归本轮管的 t；
            // 它树里嵌套的层级窗会自己从 g_tops 摘掉自己那一项。
            w->impl_->top = nullptr;
            delete w;
        }
        if (t->sdl) SDL_DestroyWindow(t->sdl);
        delete t;
    }
    g_focus = g_capture = g_hover = g_active = nullptr;
}

// ===========================================================================
// 杂项自由函数
// ===========================================================================
wxWindow* wxGetTopLevelParent(wxWindow* w)
{
    for (wxWindow* p = w; p; p = p->parent_) {
        if (p->impl_ && p->impl_->top) return p;
    }
    return nullptr;
}

wxWindow* wxGetActiveWindow() { return g_active; }

bool plat::window_handle_key_default(wxWindow* w, wxKeyEvent& ke)
{
    if (!w) return false;
    return w->default_event(ke);
}

bool plat::window_has_focus(const wxWindow* w) { return w && g_focus == w; }
