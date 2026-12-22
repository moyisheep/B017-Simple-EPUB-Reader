// SdlCompat 事件层：事件类 / wxEvtHandler / Bind / 定时器。
#pragma once
#ifndef SR_SDLCOMPAT_EVENTS_H
#define SR_SDLCOMPAT_EVENTS_H

#include "sr_base.h"

// 事件类（多态，支持 dynamic_cast）
class wxEvent {
public:
    wxEventType m_type = wxEVT_NULL;
    int m_id = wxID_ANY;
    wxObject* m_object = nullptr;
    bool m_skipped = true;
    bool m_propagationStopped = false;

    explicit wxEvent(wxEventType type = wxEVT_NULL, int id = wxID_ANY) : m_type(type), m_id(id) {}
    virtual ~wxEvent() {}
    virtual wxEvent* Clone() const { return new wxEvent(*this); }

    wxEventType GetEventType() const { return m_type; }
    int GetId() const { return m_id; }
    void SetId(int id) { m_id = id; }
    wxObject* GetEventObject() const { return m_object; }
    void SetEventObject(wxObject* o) { m_object = o; }
    void Skip(bool skip = true) { m_skipped = skip; }
    bool GetSkipped() const { return m_skipped; }
    virtual bool IsCommandEvent() const { return false; }
    void StopPropagation() { m_propagationStopped = true; }
    virtual bool ShouldPropagate() const { return false; }
    wxEvent* clone() const { return Clone(); }
};

class wxCommandEvent : public wxEvent {
public:
    wxString m_string;
    int m_int = 0;
    long m_extraLong = 0;
    wxCommandEvent(wxEventType type = wxEVT_NULL, int id = wxID_ANY) : wxEvent(type, id) {}
    wxCommandEvent(const wxCommandEvent& o) = default;
    const wxString& GetString() const { return m_string; }
    void SetString(const wxString& s) { m_string = s; }
    int GetInt() const { return m_int; }
    void SetInt(int v) { m_int = v; }
    long GetExtraLong() const { return m_extraLong; }
    void SetExtraLong(long v) { m_extraLong = v; }
    int GetSelection() const { return m_int; }
    void SetSelection(int v) { m_int = v; }
    bool IsCommandEvent() const override { return true; }
    bool ShouldPropagate() const override { return !m_propagationStopped; }
    wxEvent* Clone() const override { return new wxCommandEvent(*this); }
};

class wxNotifyEvent : public wxCommandEvent {
public:
    wxNotifyEvent(wxEventType type = wxEVT_NULL, int id = wxID_ANY) : wxCommandEvent(type, id) {}
};

class wxScrollEvent : public wxCommandEvent {
    int m_pos = 0;
    int m_orientation = wxVERTICAL;
public:
    wxScrollEvent(wxEventType type = wxEVT_NULL, int id = wxID_ANY, int pos = 0, int orient = wxVERTICAL)
        : wxCommandEvent(type, id), m_pos(pos), m_orientation(orient) {}
    int GetPosition() const { return m_pos; }
    int GetOrientation() const { return m_orientation; }
    wxEvent* Clone() const override { return new wxScrollEvent(*this); }
};

class wxContextMenuEvent : public wxCommandEvent {
    wxPoint m_pos;
public:
    wxContextMenuEvent(wxEventType type = wxEVT_NULL, int id = wxID_ANY, const wxPoint& pos = wxPoint())
        : wxCommandEvent(type, id), m_pos(pos) {}
    wxContextMenuEvent(const wxContextMenuEvent& o) = default;
    wxPoint GetPosition() const { return m_pos; }
    void SetPosition(const wxPoint& p) { m_pos = p; }
    wxEvent* Clone() const override { return new wxContextMenuEvent(*this); }
};

class wxMenu;
class wxMenuEvent : public wxCommandEvent {
public:
    wxMenu* m_menu = nullptr;
    wxMenuEvent(wxEventType type = wxEVT_NULL, int id = wxID_ANY) : wxCommandEvent(type, id) {}
    wxMenuEvent(wxEventType type, int id, wxMenu* menu) : wxCommandEvent(type, id), m_menu(menu) {}
    wxMenu* GetMenu() const { return m_menu; }
    void SetMenu(wxMenu* menu) { m_menu = menu; }
};

class wxMouseEvent : public wxEvent {
public:
    int m_x = 0, m_y = 0;
    bool m_leftDown = false;
    bool m_rightDown = false;
    bool m_middleDown = false;
    int m_wheelRotation = 0;
    int m_wheelDelta = 120;
    int m_clickCount = 0;
private:
    int m_flags = 0;
public:
    enum {
        FL_LEFT_DOWN = 1, FL_LEFT_UP = 2, FL_RIGHT_DOWN = 4, FL_RIGHT_UP = 8,
        FL_MIDDLE_DOWN = 16, FL_MIDDLE_UP = 32, FL_MOTION = 64,
        FL_CTRL = 256, FL_SHIFT = 512, FL_ALT = 1024, FL_META = 2048,
    };
    wxMouseEvent(wxEventType type = wxEVT_NULL) : wxEvent(type) {}
    wxMouseEvent(const wxMouseEvent& o) = default;
    void SetPosition(const wxPoint& p) { m_x = p.x; m_y = p.y; }
    wxPoint GetPosition() const { return wxPoint(m_x, m_y); }
    int GetX() const { return m_x; }
    int GetY() const { return m_y; }
    int GetWheelRotation() const { return m_wheelRotation; }
    int GetWheelDelta() const { return m_wheelDelta; }
    int GetClickCount() const { return m_clickCount; }
    int GetLinesPerAction() const { return 3; }
    int GetColumnsPerAction() const { return 3; }
    bool LeftDown() const { return (m_flags & FL_LEFT_DOWN) != 0; }
    bool LeftUp() const { return (m_flags & FL_LEFT_UP) != 0; }
    bool LeftDClick() const { return m_type == wxEVT_LEFT_DCLICK; }
    bool RightDown() const { return (m_flags & FL_RIGHT_DOWN) != 0; }
    bool RightUp() const { return (m_flags & FL_RIGHT_UP) != 0; }
    bool RightDClick() const { return m_type == wxEVT_RIGHT_DCLICK; }
    bool MiddleDown() const { return (m_flags & FL_MIDDLE_DOWN) != 0; }
    bool MiddleUp() const { return (m_flags & FL_MIDDLE_UP) != 0; }
    bool Moving() const { return (m_flags & FL_MOTION) != 0; }
    bool Dragging() const { return Moving() && (m_leftDown || m_rightDown || m_middleDown); }
    bool LeftIsDown() const { return m_leftDown; }
    bool RightIsDown() const { return m_rightDown; }
    bool MiddleIsDown() const { return m_middleDown; }
    bool ControlDown() const { return (m_flags & FL_CTRL) != 0; }
    bool ShiftDown() const { return (m_flags & FL_SHIFT) != 0; }
    bool AltDown() const { return (m_flags & FL_ALT) != 0; }
    bool MetaDown() const { return (m_flags & FL_META) != 0; }
    bool CmdDown() const { return ControlDown(); }
    // 「按下状态」必须和 flags 同步：wx 里 LeftIsDown() 是「此刻左键是否按着」，
    // 拖动中的 MOTION 要为真。只存 flags 而让三个成员恒为 false，会让所有
    // `if (!e.LeftIsDown())` 的拖动分支在真实鼠标下永远走「已松开」那条路
    // （选区在第一个 MOTION 就被收敛掉、中间键平移/HTML 面板拖选/看图平移同样失效）。
    void set_flags(int f)
    {
        m_flags = f;
        m_leftDown = (f & FL_LEFT_DOWN) != 0;
        m_rightDown = (f & FL_RIGHT_DOWN) != 0;
        m_middleDown = (f & FL_MIDDLE_DOWN) != 0;
    }
    int flags() const { return m_flags; }
    bool IsCommandEvent() const override { return false; }
    bool ShouldPropagate() const override { return !m_propagationStopped; }
    wxEvent* Clone() const override { return new wxMouseEvent(*this); }
};

// 键盘自动重复标记：SDL 把「按住不放」的系统重复也发成 KEY_DOWN（e.key.repeat=true）。
// 应用层要自己掌控重复节奏（首触发 300 ms、之后固定速率），必须能区分「真按下」与
// 「系统重复」，否则两套重复会叠加速率。放在高位，与修饰键位互不影响。
static constexpr int kKeyFlagAutoRepeat = 0x40000000;

class wxKeyEvent : public wxEvent {
public:
    int m_keyCode = WXK_NONE;
    wxUniChar m_unicodeKey;
    int m_flags = 0;
    wxKeyEvent(wxEventType type = wxEVT_NULL, int keyCode = WXK_NONE) : wxEvent(type), m_keyCode(keyCode) {}
    wxKeyEvent(const wxKeyEvent& o) = default;
    int GetKeyCode() const { return m_keyCode; }
    wxUniChar GetUnicodeKey() const { return m_unicodeKey; }
    bool ControlDown() const { return (m_flags & wxMouseEvent::FL_CTRL) != 0; }
    bool ShiftDown() const { return (m_flags & wxMouseEvent::FL_SHIFT) != 0; }
    bool AltDown() const { return (m_flags & wxMouseEvent::FL_ALT) != 0; }
    bool MetaDown() const { return (m_flags & wxMouseEvent::FL_META) != 0; }
    bool CmdDown() const { return ControlDown(); }
    bool HasAnyModifiers() const { return (m_flags & (wxMouseEvent::FL_CTRL | wxMouseEvent::FL_SHIFT | wxMouseEvent::FL_ALT | wxMouseEvent::FL_META)) != 0; }
    // 是否由系统的「按住重复」产生（不是用户新按下的一次）。
    bool IsAutoRepeat() const { return (m_flags & kKeyFlagAutoRepeat) != 0; }
    bool IsCommandEvent() const override { return false; }
    bool ShouldPropagate() const override { return !m_propagationStopped; }
    wxEvent* Clone() const override { return new wxKeyEvent(*this); }
};

class wxSizeEvent : public wxEvent {
    wxSize m_size;
public:
    wxSizeEvent(const wxSize& sz = wxSize(), int id = wxID_ANY) : wxEvent(wxEVT_SIZE, id), m_size(sz) {}
    wxSize GetSize() const { return m_size; }
    wxRect GetRect() const { return wxRect(0, 0, m_size.x, m_size.y); }
    wxEvent* Clone() const override { return new wxSizeEvent(*this); }
};

class wxPaintEvent : public wxEvent {
public:
    wxPaintEvent(int id = wxID_ANY) : wxEvent(wxEVT_PAINT, id) {}
    wxEvent* Clone() const override { return new wxPaintEvent(*this); }
};

class wxEraseEvent : public wxEvent {
public:
    wxEraseEvent(int id = wxID_ANY) : wxEvent(wxEVT_ERASE_BACKGROUND, id) {}
    wxEvent* Clone() const override { return new wxEraseEvent(*this); }
};

class wxCloseEvent : public wxEvent {
    bool m_veto = false;
    bool m_canVeto = true;
public:
    wxCloseEvent(wxEventType type = wxEVT_CLOSE_WINDOW, int id = wxID_ANY) : wxEvent(type, id) {}
    void Veto(bool veto = true) { m_veto = veto; if (veto) m_canVeto = true; }
    bool GetVeto() const { return m_veto; }
    bool CanVeto() const { return m_canVeto; }
    void SetCanVeto(bool v) { m_canVeto = v; }
    wxEvent* Clone() const override { return new wxCloseEvent(*this); }
};

class wxFocusEvent : public wxEvent {
    wxObject* m_win = nullptr;
public:
    wxFocusEvent(wxEventType type = wxEVT_SET_FOCUS, int id = wxID_ANY) : wxEvent(type, id) {}
    wxObject* GetWindow() const { return m_win; }
    void set_window(wxObject* w) { m_win = w; }
    wxEvent* Clone() const override { return new wxFocusEvent(*this); }
};

class wxActivateEvent : public wxEvent {
    bool m_active = false;
public:
    wxActivateEvent(wxEventType type = wxEVT_ACTIVATE, bool active = false, int id = wxID_ANY)
        : wxEvent(type, id), m_active(active) {}
    bool GetActive() const { return m_active; }
    wxEvent* Clone() const override { return new wxActivateEvent(*this); }
};

class wxIconizeEvent : public wxEvent {
    bool m_iconized = false;
public:
    wxIconizeEvent(int id = wxID_ANY, bool iconized = false) : wxEvent(wxEVT_ICONIZE, id), m_iconized(iconized) {}
    bool IsIconized() const { return m_iconized; }
    bool GetIconized() const { return m_iconized; }
    wxEvent* Clone() const override { return new wxIconizeEvent(*this); }
};

class wxWindowDestroyEvent : public wxEvent {
public:
    wxWindowDestroyEvent(int id = wxID_ANY) : wxEvent(wxEVT_DESTROY, id) {}
    wxEvent* Clone() const override { return new wxWindowDestroyEvent(*this); }
};

class wxMouseCaptureLostEvent : public wxEvent {
public:
    wxMouseCaptureLostEvent(int id = wxID_ANY) : wxEvent(wxEVT_MOUSE_CAPTURE_LOST, id) {}
    wxEvent* Clone() const override { return new wxMouseCaptureLostEvent(*this); }
};

class wxTimerEvent : public wxEvent {
public:
    wxTimerEvent(int id = wxID_ANY) : wxEvent(wxEVT_TIMER, id) {}
    int GetTimerId() const { return m_id; }
    int GetInterval() const { return 0; }
    wxEvent* Clone() const override { return new wxTimerEvent(*this); }
};

// ---------------------------------------------------------------------------
// wxEventFilter / wxEvtHandler
// ---------------------------------------------------------------------------
class wxEvtHandler;

class wxEventFilter {
public:
    enum { Event_Skip = -1, Event_Veto = 0, Event_Processed = 1 };
    virtual ~wxEventFilter() {}
    virtual int FilterEvent(wxEvent& event) = 0;
};

namespace plat {
    void call_after(std::function<void()> fn);
} // namespace plat

class wxEvtHandler : public wxObject {
public:
    struct SrHandler {
        int type = wxEVT_NULL;
        int id = wxID_ANY;
        int lastId = -1;
        std::function<void(wxEvent&)> fn;
        const void* obj = nullptr;
        std::vector<unsigned char> key;
    };
    std::vector<SrHandler> m_handlers;
    wxEvtHandler* m_parent = nullptr;

    wxEvtHandler() {}
    virtual ~wxEvtHandler() {}

    static std::vector<wxEventFilter*>& event_filters();
    static void AddFilter(wxEventFilter* f) { event_filters().push_back(f); }
    static void RemoveFilter(wxEventFilter* f) {
        auto& v = event_filters();
        v.erase(std::remove(v.begin(), v.end(), f), v.end());
    }

    virtual wxEvtHandler* GetEventHandler() { return this; }

    virtual bool default_event(wxEvent&) { return false; }

    // ---- Bind：成员函数 ----
    template<class C, class E>
    void Bind(wxEventType type, void (C::*m)(E&), C* obj, int id = wxID_ANY, int lastId = -1) {
        const void* o = static_cast<const void*>(obj);
        std::function<void(wxEvent&)> fn = [obj, m](wxEvent& ev) {
            (obj->*m)(dynamic_cast<E&>(ev));
        };
        bind_handler(type, id, lastId, std::move(fn), o, key_of(m));
    }
    template<class C, class E>
    void Bind(wxEventType type, void (C::*m)(E&) const, C* obj, int id = wxID_ANY, int lastId = -1) {
        const void* o = static_cast<const void*>(obj);
        std::function<void(wxEvent&)> fn = [obj, m](wxEvent& ev) {
            (obj->*m)(dynamic_cast<E&>(ev));
        };
        bind_handler(type, id, lastId, std::move(fn), o, key_of(m));
    }
    // ---- Bind：函数指针 ----
    template<class E>
    void Bind(wxEventType type, void (*fn)(E&), int id = wxID_ANY, int lastId = -1) {
        std::function<void(wxEvent&)> f = [fn](wxEvent& ev) { fn(dynamic_cast<E&>(ev)); };
        std::vector<unsigned char> key(sizeof(fn));
        std::memcpy(key.data(), &fn, sizeof(fn));
        bind_handler(type, id, lastId, std::move(f), nullptr, std::move(key));
    }
    // ---- Bind：lambda / std::function ----
    template<class F>
    void Bind(wxEventType type, F&& fn) {
        bind_generic(type, wxID_ANY, -1, std::forward<F>(fn));
    }
    template<class F>
    void Bind(wxEventType type, F&& fn, int id, int lastId = -1) {
        bind_generic(type, id, lastId, std::forward<F>(fn));
    }

    // ---- Unbind ----
    template<class C, class E>
    void Unbind(wxEventType type, void (C::*m)(E&), C* obj = nullptr, int id = wxID_ANY, int lastId = -1) {
        unbind_handler(type, static_cast<const void*>(obj), key_of(m), obj != nullptr, id, lastId);
    }
    template<class C, class E>
    void Unbind(wxEventType type, void (C::*m)(E&) const, C* obj = nullptr, int id = wxID_ANY, int lastId = -1) {
        unbind_handler(type, static_cast<const void*>(obj), key_of(m), obj != nullptr, id, lastId);
    }
    template<class E>
    void Unbind(wxEventType type, void (*fn)(E&), int id = wxID_ANY, int lastId = -1) {
        std::vector<unsigned char> key(sizeof(fn));
        std::memcpy(key.data(), &fn, sizeof(fn));
        unbind_handler(type, nullptr, key, false, id, lastId);
    }
    void Unbind(wxEventType type, int id = wxID_ANY, int lastId = -1) {
        unbind_handler(type, nullptr, {}, false, id, lastId);
    }

    // ---- 事件派发 ----
    bool ProcessEvent(wxEvent& ev);
    bool ProcessEventLocally(wxEvent& ev);
    bool dispatch_handlers(wxEvent& ev);

    template<class F>
    void CallAfter(F&& f) { plat::call_after(std::function<void()>(std::forward<F>(f))); }

    template<class T>
    bool GetEventTableClass() const { return false; }

protected:
    void bind_handler(wxEventType type, int id, int lastId, std::function<void(wxEvent&)> fn,
                const void* obj, std::vector<unsigned char> key) {
        SrHandler h;
        h.type = type; h.id = id; h.lastId = lastId; h.fn = std::move(fn); h.obj = obj; h.key = std::move(key);
        m_handlers.push_back(std::move(h));
    }
    template<class M>
    static std::vector<unsigned char> key_of(M m) {
        std::vector<unsigned char> k(sizeof(M));
        std::memcpy(k.data(), &m, sizeof(M));
        return k;
    }
    void unbind_handler(wxEventType type, const void* obj, const std::vector<unsigned char>& key,
                   bool matchObj, int id, int lastId);

    template<class F>
    void bind_generic(wxEventType type, int id, int lastId, F&& fn) {
        using D = std::decay_t<F>;
        if constexpr (std::is_pointer_v<D> && std::is_function_v<std::remove_pointer_t<D>>) {
            Bind(type, fn, id, lastId);
        } else {
            auto holder = std::make_shared<D>(std::forward<F>(fn));
            std::function<void(wxEvent&)> wrapper = [holder](wxEvent& ev) mutable {
                invoke_handler(*holder, ev);
            };
            bind_handler(type, id, lastId, std::move(wrapper), nullptr, {});
        }
    }
    template<class F>
    static void invoke_handler(F& fn, wxEvent& ev) {
        if constexpr (std::is_invocable_v<F&, wxEvent&>) {
            fn(ev);
            return;
        }
        if constexpr (std::is_invocable_v<F&>) {
            fn(); // 无参 lambda / 函数（wx Bind 允许）
            return;
        } else {
#define SR_TRY_EV(E) \
            if constexpr (std::is_invocable_v<F&, E&>) { \
                if (auto* p = dynamic_cast<E*>(&ev)) { fn(*p); return; } \
            }
            SR_TRY_EV(wxScrollEvent)
            SR_TRY_EV(wxContextMenuEvent)
            SR_TRY_EV(wxMenuEvent)
            SR_TRY_EV(wxSizeEvent)
            SR_TRY_EV(wxPaintEvent)
            SR_TRY_EV(wxTimerEvent)
            SR_TRY_EV(wxKeyEvent)
            SR_TRY_EV(wxMouseEvent)
            SR_TRY_EV(wxFocusEvent)
            SR_TRY_EV(wxCloseEvent)
            SR_TRY_EV(wxActivateEvent)
            SR_TRY_EV(wxIconizeEvent)
            SR_TRY_EV(wxWindowDestroyEvent)
            SR_TRY_EV(wxMouseCaptureLostEvent)
            SR_TRY_EV(wxEraseEvent)
            SR_TRY_EV(wxCommandEvent)
#undef SR_TRY_EV
        }
    }
};

// ---------------------------------------------------------------------------
// wxTimer
// ---------------------------------------------------------------------------
class wxTimer : public wxEvtHandler {
public:
    wxEvtHandler* owner_ = nullptr;
    int id_ = wxID_ANY;
    int interval_ = -1;
    bool oneShot_ = false;
    bool running_ = false;
    long long due_ = 0; // 绝对毫秒（steady clock）
    bool in_registry_ = false;
    // owner 生命周期弱引用：owner 窗口销毁后定时器不再派发（避免悬垂 owner_）。
    std::weak_ptr<int> ownerAlive_;

    explicit wxTimer(wxEvtHandler* owner = nullptr, int id = wxID_ANY);
    ~wxTimer() override;
    void SetOwner(wxEvtHandler* owner, int id = wxID_ANY);
    wxEvtHandler* GetOwner() const { return owner_; }
    int GetId() const { return id_; }
    bool Start(int milliseconds = -1, bool oneShot = false);
    bool StartOnce(int milliseconds = -1) { return Start(milliseconds, true); }
    void Stop();
    bool IsRunning() const { return running_; }
    void SetInterval(int ms) { interval_ = ms; }
    int GetInterval() const { return interval_; }
};

#endif // SR_SDLCOMPAT_EVENTS_H
