// SdlCompatCore.cpp —— wx 兼容层核心：程序入口、事件循环、事件派发、定时器、
// CallAfter、剪贴板、显示/路径/时间/外部启动等自由函数与对话框。
#include "SdlCompatInternal.h"
#include "../DebugLog.h"

#if defined(_WIN32)
#define SDL_MAIN_HANDLED 1
#endif
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <clocale>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#include <commdlg.h>
#undef Yield // winbase.h 把 Yield 定义为宏，覆盖 wxApp::Yield
#else
#include <unistd.h>
#endif

// ---------------------------------------------------------------------------
// 系统默认界面字体
// ---------------------------------------------------------------------------
wxFont plat::system_ui_font()
{
#if defined(_WIN32)
    static const wxFont sys = [] {
        NONCLIENTMETRICSW ncm{};
        ncm.cbSize = sizeof(ncm);
        if (::SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0)) {
            const LOGFONTW& lf = ncm.lfMessageFont;
            wxFont f;
            if (lf.lfFaceName[0]) f.SetFaceName(wxString(lf.lfFaceName));
            // lfHeight 是当前系统 DPI 下的像素高（负值 = 字符高），折算成磅值。
            UINT dpi = 96;
            if (HMODULE user32 = ::GetModuleHandleW(L"user32.dll")) {
                using GetDpiForSystemFn = UINT(WINAPI*)();
                if (auto fn = reinterpret_cast<GetDpiForSystemFn>(reinterpret_cast<void*>(
                        ::GetProcAddress(user32, "GetDpiForSystem"))))
                    dpi = fn();
            }
            const int px = lf.lfHeight < 0 ? -lf.lfHeight : lf.lfHeight;
            f.SetFractionalPointSize(px > 0 ? px * 72.0 / static_cast<double>(dpi) : 9.0);
            if (lf.lfWeight >= FW_SEMIBOLD) f.SetWeight(wxFONTWEIGHT_BOLD);
            if (f.GetFaceName().empty()) f.SetFaceName(wxString(L"Segoe UI"));
            return f;
        }
        wxFont f(9, wxFONTFAMILY_DEFAULT, wxFONTSTYLE_NORMAL, wxFONTWEIGHT_NORMAL);
        f.SetFaceName(wxString(L"Segoe UI"));
        return f;
    }();
    return sys;
#else
    return wxFont(9, wxFONTFAMILY_DEFAULT, wxFONTSTYLE_NORMAL, wxFONTWEIGHT_NORMAL);
#endif
}

// ---------------------------------------------------------------------------
// 全局对象
// ---------------------------------------------------------------------------
wxApp* wxTheApp = nullptr;
wxBitmap wxNullBitmap;
const wxBrush* const wxTRANSPARENT_BRUSH =
    new wxBrush(wxColour(0, 0, 0, 0), wxBRUSHSTYLE_TRANSPARENT);
const wxPen* const wxTRANSPARENT_PEN =
    new wxPen(wxColour(0, 0, 0, 0), 1, wxBRUSHSTYLE_TRANSPARENT);

static wxClipboard g_clipboard_storage;
wxClipboard* wxTheClipboard = &g_clipboard_storage;


// ---------------------------------------------------------------------------
// UTF-8 / UTF-16 转换（手写，跨平台）
// ---------------------------------------------------------------------------
std::wstring plat::utf8_to_wide(const char* s, size_t n)
{
    std::wstring out;
    if (!s) return out;
    out.reserve(n);
    size_t i = 0;
    while (i < n) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        unsigned int cp = 0;
        size_t extra = 0;
        if (c < 0x80) { cp = c; }
        else if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; extra = 1; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; extra = 2; }
        else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; extra = 3; }
        else { ++i; continue; }
        if (i + extra >= n) break;
        bool ok = true;
        for (size_t k = 1; k <= extra; ++k) {
            unsigned char cc = static_cast<unsigned char>(s[i + k]);
            if ((cc & 0xC0) != 0x80) { ok = false; break; }
            cp = (cp << 6) | (cc & 0x3F);
        }
        if (!ok) { ++i; continue; }
        i += extra + 1;
        if (cp <= 0xFFFF) {
            out.push_back(static_cast<wchar_t>(cp));
        } else if (cp <= 0x10FFFF) {
            // wchar_t 宽度随平台不同：Windows 16 位需代理对，Linux/macOS 32 位直接
            // 存码点（写代理对会把一个字符拆成两个 wchar_t，往返即被当成两个字符）。
            if constexpr (sizeof(wchar_t) == 2) {
                cp -= 0x10000;
                out.push_back(static_cast<wchar_t>(0xD800 + (cp >> 10)));
                out.push_back(static_cast<wchar_t>(0xDC00 + (cp & 0x3FF)));
            } else {
                out.push_back(static_cast<wchar_t>(cp));
            }
        }
    }
    return out;
}

std::wstring plat::utf8_to_wide(const std::string& s) { return plat::utf8_to_wide(s.c_str(), s.size()); }

std::string plat::wide_to_utf8(const wchar_t* s, size_t n)
{
    std::string out;
    if (!s) return out;
    out.reserve(n * 2);
    for (size_t i = 0; i < n; ++i) {
        unsigned int cp = static_cast<unsigned int>(s[i]);
        // 仅 16 位 wchar_t 平台存在代理对（32 位平台补充平面码点直接就是一个 wchar_t）。
        if constexpr (sizeof(wchar_t) == 2) {
            if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < n) {
                unsigned int lo = static_cast<unsigned int>(s[i + 1]);
                if (lo >= 0xDC00 && lo <= 0xDFFF) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    ++i;
                }
            }
        }
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }
    return out;
}

std::string plat::wide_to_utf8(const std::wstring& s) { return plat::wide_to_utf8(s.c_str(), s.size()); }

// 派发层存活检查（窗口可能被 Destroy 立即 delete）
static bool handler_alive(const wxEvtHandler* h)
{
    return h && !std::weak_ptr<int>(h->m_alive).expired();
}

// ---------------------------------------------------------------------------
// 时间 / 唤醒事件 / CallAfter 队列
// ---------------------------------------------------------------------------
unsigned long long plat::monotonic_ms()
{
    using namespace std::chrono;
    return static_cast<unsigned long long>(
        duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

static Uint32 g_wake_type = 0;
static bool g_quit_requested = false;

static void ensure_wake_type()
{
    if (g_wake_type == 0) {
        Uint32 t = SDL_RegisterEvents(1);
        g_wake_type = (t != 0) ? t : SDL_EVENT_USER;
    }
}

void plat::core_wake()
{
    ensure_wake_type();
    SDL_Event ev;
    SDL_zero(ev);
    ev.type = g_wake_type;
    SDL_PushEvent(&ev);
}

bool plat::wake_event(const SDL_Event& e)
{
    ensure_wake_type();
    return e.type == g_wake_type;
}

bool plat::take_quit_requested()
{
    // 仅用于事件循环判断内部退出；不自动清零，由循环自行处理
    return g_quit_requested;
}
void plat::reset_quit_requested() { g_quit_requested = false; }

static std::mutex g_after_mutex;
static std::deque<std::function<void()>> g_after_queue;

void plat::call_after(std::function<void()> fn)
{
    {
        std::lock_guard<std::mutex> lk(g_after_mutex);
        g_after_queue.push_back(std::move(fn));
    }
    plat::core_wake();
}

void plat::drain_call_after()
{
    for (;;) {
        std::function<void()> fn;
        {
            std::lock_guard<std::mutex> lk(g_after_mutex);
            if (g_after_queue.empty()) break;
            fn = std::move(g_after_queue.front());
            g_after_queue.pop_front();
        }
        try {
            fn();
        } catch (...) {
            if (wxTheApp && !wxTheApp->OnExceptionInMainLoop()) {
                // 未处理异常：交由外层循环结束
                g_quit_requested = true;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// 定时器注册表
// ---------------------------------------------------------------------------
static std::vector<wxTimer*> g_timers;
static int g_timer_id_seq = 100000; // wxTimer(owner) 自动分配唯一 id（wx 语义）

wxTimer::wxTimer(wxEvtHandler* owner, int id) : owner_(owner), id_(id)
{
    if (owner_) ownerAlive_ = owner_->m_alive;
    if (id_ == wxID_ANY) id_ = ++g_timer_id_seq;
    g_timers.push_back(this);
    in_registry_ = true;
}

wxTimer::~wxTimer()
{
    if (in_registry_) {
        auto it = std::find(g_timers.begin(), g_timers.end(), this);
        if (it != g_timers.end()) g_timers.erase(it);
        in_registry_ = false;
    }
}

void wxTimer::SetOwner(wxEvtHandler* owner, int id)
{
    owner_ = owner;
    ownerAlive_ = owner ? std::weak_ptr<int>(owner->m_alive) : std::weak_ptr<int>();
    id_ = id;
}

bool wxTimer::Start(int milliseconds, bool oneShot)
{
    if (owner_ && ownerAlive_.expired()) return false;
    if (milliseconds < 0) milliseconds = interval_;
    if (milliseconds < 0) return false;
    interval_ = milliseconds;
    oneShot_ = oneShot;
    running_ = true;
    due_ = static_cast<long long>(plat::monotonic_ms()) + milliseconds;
    return true;
}

void wxTimer::Stop()
{
    running_ = false;
}

long long plat::next_timer_due_ms()
{
    long long best = -1;
    for (wxTimer* t : g_timers) {
        if (!t || !t->running_) continue;
        if (best < 0 || t->due_ < best) best = t->due_;
    }
    return best;
}

void plat::timers_fire_due()
{
    const long long now = static_cast<long long>(plat::monotonic_ms());
    // 先复制存活令牌再派发：前一个定时器回调可能销毁（delete）后续定时器的
    // owner 窗口并连带销毁定时器本身，直接解引用裸指针会 UAF。
    struct Due {
        wxTimer* timer;
        std::weak_ptr<int> alive;
    };
    std::vector<Due> due;
    for (wxTimer* t : g_timers) {
        if (t && t->running_ && t->due_ <= now) due.push_back({t, t->m_alive});
    }
    for (const Due& d : due) {
        if (d.alive.expired()) continue;
        wxTimer* t = d.timer;
        // 派发前检查仍在注册表（可能在前一个定时器回调中被销毁）
        if (std::find(g_timers.begin(), g_timers.end(), t) == g_timers.end()) continue;
        if (!t->running_) continue;
        if (t->owner_ && t->ownerAlive_.expired()) { t->running_ = false; continue; }
        if (t->oneShot_) t->running_ = false;
        else t->due_ = now + std::max(1, t->interval_);
        wxTimerEvent ev(t->id_);
        wxEvtHandler* owner = t->owner_;
        if (!owner) continue;
        try {
            owner->ProcessEventLocally(ev);
        } catch (...) {
            if (wxTheApp && !wxTheApp->OnExceptionInMainLoop()) g_quit_requested = true;
        }
    }
}

// ---------------------------------------------------------------------------
// 事件派发
// ---------------------------------------------------------------------------
std::vector<wxEventFilter*>& wxEvtHandler::event_filters()
{
    static std::vector<wxEventFilter*> filters;
    return filters;
}

bool wxEvtHandler::dispatch_handlers(wxEvent& ev)
{
    // 快照派发：回调可能 Destroy（立即 delete）当前窗口，栈上 vector 会悬垂。
    const std::vector<SrHandler> snapshot = m_handlers;
    for (size_t i = snapshot.size(); i-- > 0;) {
        const SrHandler& h = snapshot[i];
        if (h.type != wxEVT_NULL && h.type != ev.m_type) continue;
        if (h.id != wxID_ANY) {
            const int eid = ev.GetId();
            if (h.lastId == -1) {
                if (eid != h.id) continue;
            } else {
                if (eid < h.id || eid > h.lastId) continue;
            }
        }
        ev.m_skipped = false;
        if (h.fn) h.fn(ev);
        if (!ev.m_skipped) return true;
    }
    return false;
}

bool wxEvtHandler::ProcessEventLocally(wxEvent& ev)
{
    if (!ev.m_object) ev.m_object = this;
    if (dispatch_handlers(ev)) return true;
    return default_event(ev);
}

bool wxEvtHandler::ProcessEvent(wxEvent& ev)
{
    if (!ev.m_object) ev.m_object = this;
    auto& filters = event_filters();
    for (size_t i = filters.size(); i-- > 0;) {
        if (i >= filters.size()) continue;
        wxEventFilter* f = filters[i];
        if (!f) continue;
        const int r = f->FilterEvent(ev);
        if (r != wxEventFilter::Event_Skip) {
            if (r == wxEventFilter::Event_Processed) return true;
            return true; // Veto：事件被吸收
        }
    }
    if (dispatch_handlers(ev)) return true;
    if (default_event(ev)) return true;
    if (ev.ShouldPropagate()) {
        wxEvtHandler* p = m_parent;
        while (p) {
            if (!handler_alive(p)) break;
            if (p->ProcessEventLocally(ev)) return true;
            p = p->m_parent;
        }
    }
    return false;
}

void wxEvtHandler::unbind_handler(wxEventType type, const void* obj,
                             const std::vector<unsigned char>& key,
                             bool matchObj, int id, int lastId)
{
    auto& v = m_handlers;
    v.erase(std::remove_if(v.begin(), v.end(), [&](const SrHandler& h) {
        if (h.type != type) return false;
        if (matchObj) {
            if (h.obj != obj) return false;
            if (!key.empty() && h.key != key) return false;
        } else if (!key.empty()) {
            if (h.key != key) return false;
        }
        if (id != wxID_ANY && h.id != id) return false;
        if (lastId != -1 && h.lastId != lastId) return false;
        return true;
    }), v.end());
}

// ---------------------------------------------------------------------------
// wxColour::GetAsString
// ---------------------------------------------------------------------------
wxString wxColour::GetAsString(long flags) const
{
    (void)flags;
    wchar_t buf[16];
    std::swprintf(buf, 16, L"#%02X%02X%02X",
                  static_cast<unsigned int>(r_), static_cast<unsigned int>(g_),
                  static_cast<unsigned int>(b_));
    return wxString(buf);
}

// ---------------------------------------------------------------------------
// wxApp
// ---------------------------------------------------------------------------
wxApp::wxApp() {}
wxApp::~wxApp() {}

void wxApp::OnInitCmdLine(wxCmdLineParser& parser) { (void)parser; }

bool wxApp::OnCmdLineParsed(wxCmdLineParser& parser) { (void)parser; return true; }

bool wxApp::OnInit()
{
    wxCmdLineParser parser;
    OnInitCmdLine(parser);
    if (!parser.Parse(argc_, argv_)) return false;
    if (!OnCmdLineParsed(parser)) return false;
    return true;
}

int wxApp::OnExit() { return 0; }

// 定义在文件末尾（setter 旁边）；主循环异常处理在它之前，需要前置声明。
static wxMainLoopExceptionHandler_t g_main_loop_exception_handler;

bool wxApp::OnExceptionInMainLoop()
{
    if (g_main_loop_exception_handler) g_main_loop_exception_handler();
    std::fprintf(stderr, "SimpleReader: unhandled exception in main loop\n");
    std::fflush(stderr);
    return false;
}

wxApp::AppearanceResult wxApp::SetAppearance(Appearance appearance)
{
    // SDL3 无主题外观 API：DWM 标题栏深浅色由兼容层应用（对应 wx MSW 行为）
    extern void set_titlebar_dark(bool dark);
    set_titlebar_dark(appearance == Appearance::Dark);
    return AppearanceResult::Ok;
}

void wxApp::ExitMainLoop()
{
    exit_main_loop_ = true;
    plat::core_wake();
}

void wxApp::Yield(bool onlyIfNeeded)
{
    (void)onlyIfNeeded;
    plat::drain_call_after();
    plat::timers_fire_due();
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        if (e.type == SDL_EVENT_QUIT) { g_quit_requested = true; continue; }
        plat::window_handle_sdl_event(e);
    }
    plat::flush_deferred_delete();
    plat::paint_dirty_toplevels();
    plat::flush_deferred_delete();
}

bool wxCmdLineParser::Parse(int argc, wchar_t** argv)
{
    params_.clear();
    for (int i = 1; i < argc; ++i) {
        if (!argv[i]) continue;
        const wchar_t* a = argv[i];
        if (a[0] == L'-' || a[0] == L'/') {
            // 忽略选项样式参数（本项目只用位置参数）
            if (a[0] == L'-') continue;
        }
        params_.push_back(wxString(a));
    }
    return true;
}

// ---------------------------------------------------------------------------
// 剪贴板
// ---------------------------------------------------------------------------
bool wxClipboard::Open()
{
    open_ = true;
    return true;
}
void wxClipboard::Close() { open_ = false; }
void wxClipboard::Clear() { SDL_SetClipboardText(""); }

bool wxClipboard::SetData(wxDataObject* data)
{
    bool ok = false;
    if (auto* t = dynamic_cast<wxTextDataObject*>(data)) {
        ok = SDL_SetClipboardText(plat::wide_to_utf8(t->GetText().wstr()).c_str());
    }
    delete data;
    return ok;
}

bool wxClipboard::GetData(wxDataObject& data)
{
    auto* t = dynamic_cast<wxTextDataObject*>(&data);
    if (!t) return false;
    char* txt = SDL_GetClipboardText();
    if (!txt) return false;
    t->SetText(wxString::FromUTF8(txt));
    SDL_free(txt);
    return true;
}

bool wxClipboard::IsSupported(int format)
{
    return format == wxDF_UNICODETEXT;
}

// ---------------------------------------------------------------------------
// 显示 / 鼠标 / 时间 / 启动
// ---------------------------------------------------------------------------
static std::vector<SDL_DisplayID> display_ids()
{
    std::vector<SDL_DisplayID> out;
    int count = 0;
    SDL_DisplayID* ids = SDL_GetDisplays(&count);
    if (ids) {
        out.assign(ids, ids + count);
        SDL_free(ids);
    }
    return out;
}

size_t wxDisplay::GetCount()
{
    return display_ids().size();
}

int wxDisplay::GetFromPoint(const wxPoint& pt)
{
    // wx 逻辑屏幕坐标 → SDL 物理屏幕像素
    const wxPoint phys = plat::logical_to_physical(pt);
    SDL_Point p{phys.x, phys.y};
    SDL_DisplayID id = SDL_GetDisplayForPoint(&p);
    if (id == 0) return wxNOT_FOUND;
    auto ids = display_ids();
    for (size_t i = 0; i < ids.size(); ++i) {
        if (ids[i] == id) return static_cast<int>(i);
    }
    return wxNOT_FOUND;
}

int wxDisplay::GetFromWindow(const wxWindow* win)
{
    if (!win) return wxNOT_FOUND;
    SDL_Window* sw = plat::sdl_window_of(const_cast<wxWindow*>(win));
    if (!sw) return wxNOT_FOUND;
    SDL_DisplayID id = SDL_GetDisplayForWindow(sw);
    auto ids = display_ids();
    for (size_t i = 0; i < ids.size(); ++i) {
        if (ids[i] == id) return static_cast<int>(i);
    }
    return wxNOT_FOUND;
}

wxRect wxDisplay::GetGeometry() const
{
    auto ids = display_ids();
    if (index_ < 0 || static_cast<size_t>(index_) >= ids.size()) return wxRect(0, 0, 0, 0);
    SDL_Rect r{};
    if (!SDL_GetDisplayBounds(ids[static_cast<size_t>(index_)], &r)) return wxRect(0, 0, 0, 0);
    float s = SDL_GetDisplayContentScale(ids[static_cast<size_t>(index_)]);
    if (s <= 0.01f) s = 1.0f;
    const int x0 = static_cast<int>(std::lround(r.x / s));
    const int y0 = static_cast<int>(std::lround(r.y / s));
    const int x1 = static_cast<int>(std::lround((r.x + r.w) / s));
    const int y1 = static_cast<int>(std::lround((r.y + r.h) / s));
    return wxRect(x0, y0, x1 - x0, y1 - y0);
}

wxRect wxDisplay::GetClientArea() const
{
    auto ids = display_ids();
    if (index_ < 0 || static_cast<size_t>(index_) >= ids.size()) return wxRect(0, 0, 0, 0);
    SDL_Rect r{};
    if (!SDL_GetDisplayUsableBounds(ids[static_cast<size_t>(index_)], &r)) return wxRect(0, 0, 0, 0);
    float s = SDL_GetDisplayContentScale(ids[static_cast<size_t>(index_)]);
    if (s <= 0.01f) s = 1.0f;
    const int x0 = static_cast<int>(std::lround(r.x / s));
    const int y0 = static_cast<int>(std::lround(r.y / s));
    const int x1 = static_cast<int>(std::lround((r.x + r.w) / s));
    const int y1 = static_cast<int>(std::lround((r.y + r.h) / s));
    return wxRect(x0, y0, x1 - x0, y1 - y0);
}

wxSize wxGetDisplaySize()
{
    auto ids = display_ids();
    if (ids.empty()) return wxSize(0, 0);
    SDL_Rect r{};
    if (!SDL_GetDisplayBounds(ids[0], &r)) return wxSize(0, 0);
    float s = SDL_GetDisplayContentScale(ids[0]);
    if (s <= 0.01f) s = 1.0f;
    return wxSize(static_cast<int>(std::lround(r.w / s)),
                  static_cast<int>(std::lround(r.h / s)));
}

wxPoint wxGetMousePosition()
{
    float x = 0, y = 0;
    SDL_GetGlobalMouseState(&x, &y);
    return plat::physical_to_logical(
        wxPoint(static_cast<int>(std::lround(x)), static_cast<int>(std::lround(y))));
}

bool wxGetKeyState(int key)
{
    const SDL_Keymod mods = SDL_GetModState();
    if (key == WXK_SHIFT) return (mods & SDL_KMOD_SHIFT) != 0;
    if (key == WXK_CONTROL) return (mods & SDL_KMOD_CTRL) != 0;
    if (key == WXK_ALT) return (mods & SDL_KMOD_ALT) != 0;
    return false;
}

wxLongLong wxGetLocalTimeMillis()
{
    using namespace std::chrono;
    const long long ms = duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
    return wxLongLong(ms);
}

void wxMilliSleep(unsigned long milliseconds)
{
    SDL_Delay(static_cast<Uint32>(milliseconds));
}

bool wxLaunchDefaultApplication(const wxString& document)
{
    // 统一走 SDL_OpenURL（不再 Win32 直调 ShellExecuteW）：Windows/Linux/macOS 同一实现。
    const std::string path8 = plat::wide_to_utf8(document.wstr());
    if (path8.empty()) return false;
    // file:// URI：反斜杠转正斜杠；逐字节百分号编码（中文/空格/保留字符必须编码，
    // 否则 SDL 会把非 ASCII 字节当成 URI 结构的一部分、系统拒绝打开）。
    std::string uri = "file://";
    std::string normalized;
    normalized.reserve(path8.size());
    for (char ch : path8) normalized.push_back(ch == '\\' ? '/' : ch);
    // Windows 形如 C:/dir/file → file:///C:/dir/file（三斜杠）；POSIX /dir/file → file:///dir/file。
    if (!normalized.empty() && normalized[0] != '/') uri += "/";
    static const char* kHex = "0123456789ABCDEF";
    for (unsigned char c : normalized) {
        const bool unreserved = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                                (c >= '0' && c <= '9') || c == '-' || c == '_' ||
                                c == '.' || c == '~' || c == '/' || c == ':';
        if (unreserved) {
            uri.push_back(static_cast<char>(c));
        } else {
            uri.push_back('%');
            uri.push_back(kHex[c >> 4]);
            uri.push_back(kHex[c & 0x0F]);
        }
    }
    return SDL_OpenURL(uri.c_str());
}

bool wxLaunchDefaultBrowser(const wxString& url)
{
    return SDL_OpenURL(plat::wide_to_utf8(url.wstr()).c_str());
}

void wxInitAllImageHandlers() {}

// ---------------------------------------------------------------------------
// 路径
// ---------------------------------------------------------------------------
wxStandardPaths& wxStandardPaths::Get()
{
    static wxStandardPaths inst;
    return inst;
}

wxString wxStandardPaths::GetExecutablePath() const
{
    // 统一走平台层：exe_path() 内部已处理 Win32 GetModuleFileNameW 与 Linux
    // /proc/self/exe，兼容层不再保留平台分支。
    const std::string path = plat::exe_path();
    if (path.empty()) return wxEmptyString;
    return wxString::FromUTF8(path);
}

wxString wxFileName::GetPath() const
{
    const std::wstring& s = path_.wstr();
    const size_t p = s.find_last_of(L"/\\");
    if (p == std::wstring::npos) return wxEmptyString;
    return wxString(s.substr(0, p));
}

wxString wxFileName::GetFullName() const
{
    const std::wstring& s = path_.wstr();
    const size_t p = s.find_last_of(L"/\\");
    if (p == std::wstring::npos) return wxString(s);
    return wxString(s.substr(p + 1));
}

bool wxFileName::FileExists(const wxString& path)
{
    std::error_code ec;
    return std::filesystem::exists(std::filesystem::path(path.wstr()), ec);
}

// ---------------------------------------------------------------------------
// 本地化 / 日志 / 断言
// ---------------------------------------------------------------------------
bool wxLocale::Init(int language, int flags, const wxString&)
{
    (void)language;
    (void)flags;
    return std::setlocale(LC_ALL, "") != nullptr;
}

static wxAssertHandler_t g_assert_handler = nullptr;

void wxSetAssertHandler(wxAssertHandler_t handler) { g_assert_handler = handler; }

void wxSetMainLoopExceptionHandler(wxMainLoopExceptionHandler_t handler)
{
    g_main_loop_exception_handler = handler;
}

void wxLogError(const wxString& msg)
{
    const std::string s = plat::wide_to_utf8(msg.wstr());
    std::fprintf(stderr, "%s\n", s.c_str());
    std::fflush(stderr);
}

// ---------------------------------------------------------------------------
// 对话框
// ---------------------------------------------------------------------------
int wxMessageBox(const wxString& message, const wxString& caption, int style, wxWindow* parent)
{
    (void)style;
    const std::string cap = plat::wide_to_utf8(caption.wstr());
    const std::string msg = plat::wide_to_utf8(message.wstr());
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION,
                             cap.empty() ? "SimpleReader" : cap.c_str(),
                             msg.c_str(), plat::sdl_window_of(parent));
    return wxID_OK;
}

namespace {

struct FileDlgShared {
    std::atomic<bool> done{false};
    std::mutex mtx;
    std::string path;
    std::vector<std::string> names;
    std::vector<std::string> patterns;
    std::vector<SDL_DialogFileFilter> filters;
};

void SDLCALL file_dialog_callback(void* userdata, const char* const* filelist, int filter)
{
    (void)filter;
    auto* st = static_cast<FileDlgShared*>(userdata);
    if (!st) return;
    {
        std::lock_guard<std::mutex> lk(st->mtx);
        if (filelist && filelist[0] && filelist[0][0]) st->path = filelist[0];
    }
    st->done.store(true);
    plat::core_wake();
}

void parse_wildcard(const std::string& wildcard, FileDlgShared& out)
{
    std::vector<std::string> parts;
    size_t start = 0;
    while (start <= wildcard.size()) {
        const size_t bar = wildcard.find('|', start);
        if (bar == std::string::npos) {
            parts.push_back(wildcard.substr(start));
            break;
        }
        parts.push_back(wildcard.substr(start, bar - start));
        start = bar + 1;
    }
    // wx 通配符 "*..;*.xxx" → SDL3 扩展名列表 "xxx;yyy"（SDL 只接受字母数字/-_/;，
    // 除整体 "*" 外不允许 '*'）。"*.*"/"*. *" 等通配映射为整体 "*"。
    auto to_sdl_pattern = [](const std::string& wxpat) {
        std::string res;
        size_t start = 0;
        while (start <= wxpat.size()) {
            const size_t semi = wxpat.find(';', start);
            std::string tok = wxpat.substr(start, semi == std::string::npos ? std::string::npos : semi - start);
            while (!tok.empty() && (tok.front() == ' ' || tok.front() == '\t')) tok.erase(tok.begin());
            while (!tok.empty() && (tok.back() == ' ' || tok.back() == '\t')) tok.pop_back();
            if (tok == "*" || tok == "*.*") return std::string("*");
            if (tok.rfind("*.", 0) == 0) tok = tok.substr(2);
            else if (tok.rfind(".", 0) == 0) tok = tok.substr(1);
            else if (!tok.empty() && tok.front() == '*') tok = tok.substr(1);
            if (!tok.empty()) {
                if (!res.empty()) res += ';';
                res += tok;
            }
            if (semi == std::string::npos) break;
            start = semi + 1;
        }
        return res.empty() ? std::string("*") : res;
    };
    for (size_t i = 0; i + 1 < parts.size(); i += 2) {
        out.names.push_back(parts[i].empty() ? std::string("Files") : parts[i]);
        out.patterns.push_back(parts[i + 1].empty() ? std::string("*") : to_sdl_pattern(parts[i + 1]));
    }
    out.filters.reserve(out.names.size());
    for (size_t i = 0; i < out.names.size(); ++i) {
        SDL_DialogFileFilter f{};
        f.name = out.names[i].c_str();
        f.pattern = out.patterns[i].c_str();
        out.filters.push_back(f);
    }
}

// SDL3 文件对话框全部为 void + 回调；此处泵主循环等待回调完成。
bool run_file_dialog(bool save, bool folder, SDL_Window* win, const std::string& wc,
                        const std::string& defaultLoc, std::string& outPath)
{
    auto st = std::make_shared<FileDlgShared>();
    if (!folder) parse_wildcard(wc, *st);
    const char* loc = defaultLoc.empty() ? nullptr : defaultLoc.c_str();
    if (folder) {
        SDL_ShowOpenFolderDialog(&file_dialog_callback, st.get(), win, loc, false);
    } else if (save) {
        SDL_ShowSaveFileDialog(&file_dialog_callback, st.get(), win,
                               st->filters.empty() ? nullptr : st->filters.data(),
                               static_cast<int>(st->filters.size()), loc);
    } else {
        SDL_ShowOpenFileDialog(&file_dialog_callback, st.get(), win,
                               st->filters.empty() ? nullptr : st->filters.data(),
                               static_cast<int>(st->filters.size()), loc, false);
    }
    while (!st->done.load()) {
        SDL_Event e;
        if (SDL_WaitEventTimeout(&e, 30)) {
            if (plat::wake_event(e)) continue;
            if (e.type == SDL_EVENT_QUIT) continue;
            plat::window_handle_sdl_event(e);
        }
        plat::drain_call_after();
        plat::timers_fire_due();
    }
    std::string result;
    {
        std::lock_guard<std::mutex> lk(st->mtx);
        result = st->path;
    }
    if (result.empty()) return false;
    outPath = result;
    return true;
}

std::string join_dir_file(const std::string& dir8, const std::string& file8)
{
    if (dir8.empty()) return file8;
    if (file8.empty()) return dir8;
    char last = dir8.back();
    if (last == '/' || last == '\\') return dir8 + file8;
    return dir8 + "/" + file8;
}

} // namespace

wxFileDialog::wxFileDialog(wxWindow* parent, const wxString& title,
                           const wxString& defaultDir, const wxString& defaultFile,
                           const wxString& wildcard, long style)
    : parent_(parent), title_(title), defaultDir_(defaultDir), defaultFile_(defaultFile),
      wildcard_(wildcard), style_(style)
{
}

int wxFileDialog::ShowModal()
{
    // default_location：目录+文件名直接拼接（UTF-8）
    std::string loc = join_dir_file(plat::wide_to_utf8(defaultDir_.wstr()),
                                    plat::wide_to_utf8(defaultFile_.wstr()));
    std::string out;
    const bool save = (style_ & wxFD_SAVE) != 0;
    if (!run_file_dialog(save, false, plat::sdl_window_of(parent_),
                            plat::wide_to_utf8(wildcard_.wstr()), loc, out))
        return wxID_CANCEL;
    path_ = wxString::FromUTF8(out);
    return wxID_OK;
}

wxString wxFileDialog::GetFilename() const
{
    return wxFileName(path_).GetFullName();
}

wxDirDialog::wxDirDialog(wxWindow* parent, const wxString& message,
                         const wxString& defaultPath, long style)
    : parent_(parent), message_(message), defaultPath_(defaultPath), style_(style) {}

int wxDirDialog::ShowModal()
{
    std::string out;
    if (!run_file_dialog(false, true, plat::sdl_window_of(parent_), std::string(),
                            plat::wide_to_utf8(defaultPath_.wstr()), out))
        return wxID_CANCEL;
    path_ = wxString::FromUTF8(out);
    return wxID_OK;
}

wxColourDialog::wxColourDialog(wxWindow* parent, wxColourData* data) : parent_(parent)
{
    if (data) data_ = *data;
}

int wxColourDialog::ShowModal()
{
#if defined(_WIN32)
    // SDL3 无跨平台取色器：Windows 使用系统原生选择框（含自定义颜色）。
    HWND owner = nullptr;
    if (parent_) {
        if (SDL_Window* sw = plat::sdl_window_of(parent_)) {
            SDL_PropertiesID props = SDL_GetWindowProperties(sw);
            owner = static_cast<HWND>(SDL_GetPointerProperty(
                props, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
        }
    }
    static COLORREF custom[16] = {};
    CHOOSECOLORW cc{};
    cc.lStructSize = sizeof(cc);
    cc.hwndOwner = owner;
    const wxColour cur = data_.GetColour();
    if (cur.IsOk()) cc.rgbResult = RGB(cur.Red(), cur.Green(), cur.Blue());
    cc.lpCustColors = custom;
    cc.Flags = CC_FULLOPEN | CC_RGBINIT | CC_ANYCOLOR;
    if (!ChooseColorW(&cc)) return wxID_CANCEL;
    data_.SetColour(wxColour(static_cast<unsigned char>(GetRValue(cc.rgbResult)),
                             static_cast<unsigned char>(GetGValue(cc.rgbResult)),
                             static_cast<unsigned char>(GetBValue(cc.rgbResult))));
    return wxID_OK;
#else
    // 非 Windows 暂无原生取色器：保持原值返回取消（不破坏调用方状态）。
    return wxID_CANCEL;
#endif
}

// ---------------------------------------------------------------------------
// 程序入口
// ---------------------------------------------------------------------------
namespace {

void dispatch_sdl_event(const SDL_Event& e)
{
    if (plat::wake_event(e)) return;
    if (e.type == SDL_EVENT_QUIT) {
        g_quit_requested = true;
        return;
    }
    plat::window_handle_sdl_event(e);
}

} // namespace

int wxEntry(int argc, wchar_t** argv)
{
    SDL_SetMainReady();
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) {
        std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    ensure_wake_type();
    plat::window_init();
    g_quit_requested = false;

    wxApp* app = wxCreateApp();
    wxTheApp = app;
    app->argc_ = argc;
    app->argv_ = argv;

    int exitCode = 0;
    bool inited = false;
    try {
        inited = app->OnInit();
    } catch (...) {
        inited = false;
    }
    if (inited) {
        // SR_LOOP_STATS：主循环节拍诊断（每秒一行：迭代数 / 绘制次数 / 绘制累计 ms / 等待 ms）。
        const bool loopStats = std::getenv("SR_LOOP_STATS") != nullptr;
        int lsIters = 0, lsPaints = 0;
        double lsPaintMs = 0.0, lsWaitMs = 0.0;
        auto lsMark = std::chrono::steady_clock::now();
        while (!app->exit_main_loop_ && !g_quit_requested && plat::has_toplevel_frames()) {
            try {
                const auto itT0 = std::chrono::steady_clock::now();
                plat::drain_call_after();
                plat::timers_fire_due();
                const long long beforeCount = plat::paint_count;
                plat::paint_dirty_toplevels();
                if (loopStats && plat::paint_count != beforeCount) {
                    lsPaints += static_cast<int>(plat::paint_count - beforeCount);
                    lsPaintMs += plat::last_toplevel_ms * static_cast<double>(plat::paint_count - beforeCount);
                }
                plat::flush_deferred_delete();
                if (g_quit_requested) break;

                int waitMs = -1;
                const long long due = plat::next_timer_due_ms();
                if (due >= 0) {
                    const long long now = static_cast<long long>(plat::monotonic_ms());
                    long long d = due - now;
                    if (d < 0) d = 0;
                    if (d > 1000) d = 1000;
                    waitMs = static_cast<int>(d);
                    // SDL3 在 Windows 用毫秒截断超时：请求 1ms 时内部剩余时间常被截为 0，
                    // 导致 WaitEventTimeout 立即返回、在定时器到期前空转数百次。向上取整到 2ms。
                    if (waitMs == 1) waitMs = 2;
                }
                if (g_quit_requested) continue;

                SDL_Event e;
                bool got = false;
                const auto waitT0 = std::chrono::steady_clock::now();
                if (waitMs < 0) got = SDL_WaitEvent(&e);
                else got = SDL_WaitEventTimeout(&e, waitMs);
                if (loopStats) {
                    lsWaitMs += std::chrono::duration<double, std::milli>(
                                    std::chrono::steady_clock::now() - waitT0).count();
                    ++lsIters;
                    const double span = std::chrono::duration<double, std::milli>(
                                            waitT0 - lsMark).count();
                    if (span >= 1000.0) {
                        char buf[192];
                        std::snprintf(buf, sizeof(buf),
                                      "[loop] iters=%d paints=%d paint_ms=%.0f wait_ms=%.0f span_ms=%.0f\n",
                                      lsIters, lsPaints, lsPaintMs, lsWaitMs, span);
                        plat::debug_log(buf);
                        lsIters = lsPaints = 0;
                        lsPaintMs = lsWaitMs = 0.0;
                        lsMark = waitT0;
                    }
                }
                if (got) {
                    dispatch_sdl_event(e);
                    while (SDL_PollEvent(&e)) dispatch_sdl_event(e);
                }
            } catch (...) {
                bool keep = false;
                try { keep = app->OnExceptionInMainLoop(); } catch (...) { keep = false; }
                if (!keep) break;
            }
        }
    }
    try {
        exitCode = app->OnExit();
    } catch (...) {
        exitCode = 1;
    }
    wxTheApp = nullptr;
    delete app;
    plat::window_shutdown();
    SDL_Quit();
    return exitCode;
}

#if defined(_WIN32)
int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int)
{
    int argc = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &argc);
    int rc = wxEntry(argc, wargv);
    if (wargv) LocalFree(wargv);
    return rc;
}
#else
int main(int argc, char** argv)
{
    std::vector<std::wstring> storage;
    storage.reserve(static_cast<size_t>(argc));
    std::vector<wchar_t*> wargv;
    wargv.reserve(static_cast<size_t>(argc) + 1);
    for (int i = 0; i < argc; ++i) storage.push_back(plat::utf8_to_wide(argv[i], std::strlen(argv[i])));
    for (auto& s : storage) wargv.push_back(&s[0]);
    return wxEntry(argc, wargv.data());
}
#endif
