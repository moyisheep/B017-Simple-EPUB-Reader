// SdlCompat 窗口层：wxWindow / 控件 / 对话框 / 布局 / 拖放。
#pragma once
#ifndef SR_SDLCOMPAT_WINDOW_H
#define SR_SDLCOMPAT_WINDOW_H

#include "sr_base.h"
#include "sr_events.h"

class wxMenuBar;
class wxAcceleratorTable;
class wxMenu;
class wxDC;
class wxDisplay;

// ---------------------------------------------------------------------------
// 拖放
// ---------------------------------------------------------------------------
class wxDropTarget {
public:
    virtual ~wxDropTarget() {}
    virtual bool OnDropFiles(wxCoord x, wxCoord y, const wxArrayString& filenames) { (void)x; (void)y; (void)filenames; return false; }
};

class wxFileDropTarget : public wxDropTarget {
public:
    ~wxFileDropTarget() override {}
};

// ---------------------------------------------------------------------------
// 布局
// ---------------------------------------------------------------------------
class wxWindow;

class wxSizer {
public:
    struct Item {
        wxWindow* window = nullptr;
        wxSizer* sizer = nullptr;
        int proportion = 0;
        int flag = 0;
        int border = 0;
        int spacer = 0;
        bool stretch = false;
    };
    std::vector<Item> items_;
    wxWindow* owner_ = nullptr;

    virtual ~wxSizer();
    virtual bool IsVertical() const { return true; }
    virtual wxSize CalcMin() const;
    void RecalcSizes();
    void Layout() { RecalcSizes(); }

    void Add(wxWindow* w, int proportion = 0, int flag = 0, int border = 0);
    void Add(wxSizer* s, int proportion = 0, int flag = 0, int border = 0);
    void AddSpacer(int size);
    void AddStretchSpacer(int proportion = 1);
    void Insert(size_t index, wxWindow* w, int proportion = 0, int flag = 0, int border = 0);
    void Insert(size_t index, wxSizer* s, int proportion = 0, int flag = 0, int border = 0);
    bool Detach(wxWindow* w);
    void Clear(bool deleteWindows = false);
};

class wxBoxSizer : public wxSizer {
public:
    int orient_ = wxHORIZONTAL;
    explicit wxBoxSizer(int orient = wxHORIZONTAL) : orient_(orient) {}
    int GetOrientation() const { return orient_; }
    bool IsVertical() const override { return orient_ == wxVERTICAL; }
};

// 事件派发内部辅助（先声明供类内 inline 使用）
namespace plat {
    bool window_handle_key_default(wxWindow* w, wxKeyEvent& ke);
    bool window_has_focus(const wxWindow* w);
} // namespace plat

// ---------------------------------------------------------------------------
// wxWindow
// ---------------------------------------------------------------------------
class wxWindow : public wxEvtHandler {
public:
    struct SrWin;
    SrWin* impl_ = nullptr;
    wxWindow* parent_ = nullptr;
    std::vector<wxWindow*> children_;
    wxWindowID id_ = wxID_ANY;
    wxString label_;
    wxString name_;
    long style_ = 0;
    wxSizer* sizer_ = nullptr;
    bool can_focus_ = true;

    wxWindow(wxWindow* parent, wxWindowID id = wxID_ANY,
             const wxPoint& pos = wxDefaultPosition, const wxSize& size = wxDefaultSize,
             long style = 0, const wxString& name = wxString());
    ~wxWindow() override;

    wxWindowID GetId() const { return id_; }
    void SetId(wxWindowID id) { id_ = id; }
    virtual wxString GetLabel() const { return label_; }
    virtual void SetLabel(const wxString& s);
    const wxString& GetName() const { return name_; }
    void SetName(const wxString& n) { name_ = n; }

    // ---- 焦点/可聚焦 ----
    virtual bool AcceptsFocus() const;
    virtual bool AcceptsFocusFromKeyboard() const;
    void SetCanFocus(bool on) { can_focus_ = on; }
    void SetFocus();
    void SetFocusFromKbd() { SetFocus(); }
    static wxWindow* FindFocus();
    virtual void on_focus(bool got);

    // ---- 尺寸/位置 ----
    virtual wxSize DoGetBestSize() const;
    wxSize GetBestSize() const { return DoGetBestSize(); }
    virtual bool Show(bool show = true);
    void Hide() { Show(false); }
    bool IsShown() const;
    bool IsShownOnScreen() const;
    virtual bool Enable(bool enable = true);
    void Disable() { Enable(false); }
    bool IsEnabled() const;
    void SetSize(int w, int h) { SetSize(wxRect(GetPosition().x, GetPosition().y, w, h)); }
    void SetSize(const wxSize& s) { SetSize(s.x, s.y); }
    void SetSize(int x, int y, int w, int h) { SetSize(wxRect(x, y, w, h)); }
    void SetSize(const wxRect& r);
    void SetClientSize(int w, int h);
    void SetClientSize(const wxSize& s) { SetClientSize(s.x, s.y); }
    void Move(int x, int y);
    void Move(const wxPoint& p) { Move(p.x, p.y); }
    void SetPosition(const wxPoint& p) { Move(p); }
    wxPoint GetPosition() const;
    wxPoint GetScreenPosition() const;
    wxSize GetSize() const;
    wxSize GetClientSize() const;
    wxRect GetClientRect() const { return wxRect(0, 0, GetClientSize().x, GetClientSize().y); }
    wxRect GetRect() const { return wxRect(GetPosition(), GetSize()); }
    wxRect GetScreenRect() const { return wxRect(GetScreenPosition(), GetSize()); }
    wxPoint ClientToScreen(const wxPoint& p) const;
    void ClientToScreen(int* x, int* y) const;
    wxPoint ScreenToClient(const wxPoint& p) const;
    void ScreenToClient(int* x, int* y) const;
    wxWindow* GetParent() const { return parent_; }
    wxWindow* GetGrandParent() const { return parent_ ? parent_->parent_ : nullptr; }
    wxWindow* GetTopLevelParent() const;
    wxWindow* GetTopLevelParent() { return static_cast<const wxWindow*>(this)->GetTopLevelParent(); }
    const std::vector<wxWindow*>& GetChildren() const { return children_; }
    void SetMinSize(const wxSize& s);
    wxSize GetMinSize() const;
    void SetMaxSize(const wxSize& s);
    wxSize GetMaxSize() const;
    int FromDIP(int v) const;
    wxSize FromDIP(const wxSize& s) const;
    wxSize GetDPI() const;
    double GetContentScaleFactor() const;

    // ---- 布局 ----
    void SetSizer(wxSizer* sizer, bool deleteOld = true);
    void SetSizerAndFit(wxSizer* sizer, bool deleteOld = true) { SetSizer(sizer, deleteOld); Fit(); }
    wxSizer* GetSizer() const { return sizer_; }
    virtual void Layout();
    virtual void Fit();
    virtual void Centre(int direction = 0);
    virtual void CentreOnParent(int direction = 0) { Centre(direction); }

    // 把输入法候选窗定位到本控件客户区内的插入符处（x/y 为逻辑坐标，h 为插入符高）。
    // 自绘输入框在每次绘制光标后调用一次；平台侧负责 DPI 与窗口偏移换算。
    void SyncImeCaret(int x, int y, int h);

    // ---- 绘制 ----
    void Refresh(bool eraseBackground = true, const wxRect* rect = nullptr);
    void Update();
    void InvalidateBestSize() { Refresh(false); } // 兼容层无最佳尺寸缓存，仅触发重绘
    virtual bool HasFocus() const { return plat::window_has_focus(this); }
    virtual void paint_compat(wxDC& dc);
    bool is_painting() const;

    // ---- 生命周期 ----
    void Destroy();
    bool Close(bool force = false);
    virtual bool try_close(bool force);
    void Raise();
    void Lower();

    // ---- 鼠标 ----
    void CaptureMouse();
    void ReleaseMouse();
    bool HasCapture() const;
    static wxWindow* GetCapture();
    void SetCursor(const wxCursor& c);

    // ---- 拖放 ----
    void SetDropTarget(wxDropTarget* t);
    wxDropTarget* GetDropTarget() const;
    wxDropTarget* take_drop_target();

    // ---- 外观 ----
    void SetFont(const wxFont& f);
    const wxFont& GetFont() const;
    const wxFont& GetDefaultFont() const;
    void SetForegroundColour(const wxColour& c);
    wxColour GetForegroundColour() const;
    void SetBackgroundColour(const wxColour& c);
    wxColour GetBackgroundColour() const;
    void SetBackgroundStyle(int style);
    int GetBackgroundStyle() const;
    // 弹层圆角：仅对独立顶层弹层窗（wxPopupWindow 等）生效，且必须在窗口首次创建前调用，
    // 因为「四角真透明」要靠创建时的 SDL_WINDOW_TRANSPARENT。半径以 DIP 计，按窗口缩放取整像素。
    void SetCornerRadiusDip(int dip);
    void SetTitle(const wxString& t);
    wxString GetTitle() const;
    void SetHint(const wxString& h) { hint_ = h; }
    wxString GetHint() const { return hint_; }

    // ---- 顶层窗口能力（非顶层窗口为空实现）----
    void Maximize(bool maximize = true);
    void Iconize(bool iconize = true);
    bool IsMaximized() const;
    bool IsIconized() const;
    // 图标应用：SDL 侧窗口图标取可执行文件内嵌资源（Windows 默认行为），本兼容层
    // 不解码 .ico 像素，因此这里只留痕不生效——不写静默空实现（调用点有 5 处）。
    virtual void SetIcons(const wxIconBundle& b);
    virtual void SetMenuBar(wxMenuBar* bar);
    wxMenuBar* GetMenuBar() const;
    void SetAcceleratorTable(const wxAcceleratorTable& table);
    void SetAcceleratorTable(const wxAcceleratorTable* table);

    wxEvtHandler* GetEventHandler() override { return this; }
    bool default_event(wxEvent& ev) override;

    // 内部：登记子窗口
    void add_child(wxWindow* c);
    void remove_child(wxWindow* c);
    void set_font_recursive(const wxFont& f);
    void notify_children_size();

protected:
    wxString hint_;
};

class wxPanel : public wxWindow {
public:
    wxPanel(wxWindow* parent, wxWindowID id = wxID_ANY,
            const wxPoint& pos = wxDefaultPosition, const wxSize& size = wxDefaultSize,
            long style = 0, const wxString& name = wxString())
        : wxWindow(parent, id, pos, size, style, name) {}
};

class wxTopLevelWindow : public wxWindow {
public:
    wxTopLevelWindow(wxWindow* parent, wxWindowID id, const wxString& title,
                     const wxPoint& pos = wxDefaultPosition, const wxSize& size = wxDefaultSize,
                     long style = 0, const wxString& name = wxString())
        : wxWindow(parent, id, pos, size, style, name) { title_ = title; }
    virtual ~wxTopLevelWindow() {}
    void ShowWithoutActivating() { Show(true); }
    wxString title_;
};

class wxFrame : public wxTopLevelWindow {
public:
    wxFrame(wxWindow* parent, wxWindowID id, const wxString& title,
            const wxPoint& pos = wxDefaultPosition, const wxSize& size = wxDefaultSize,
            long style = wxDEFAULT_FRAME_STYLE, const wxString& name = wxString())
        : wxTopLevelWindow(parent, id, title, pos, size, style, name) {}
    ~wxFrame() override {}
    // 全屏：SDL3 桌面全屏（不切显示模式），失败回退「去边框 + 最大化」并留日志。
    // 历史：7a76673b 的原样实现曾因「连续 6 轮切换后进程落进无窗口僵尸态」被撤回，
    // 当时无装置、根因未定位。现在的前置条件是装置先行（plat::window_probe_state +
    // sr_test_fs_rounds 钩子），验收要求 20 轮切换 20/20 无僵尸；不加装置不许再改这里。
    virtual bool ShowFullScreen(bool fullscreen = true, long style = 0);
    // 只读状态：从 SDL 窗口标志真读；回退态（去边框+最大化）同样算全屏，否则壳层会把
    // chrome 又画回来、回退等于没生效。
    virtual bool IsFullScreen() const;
    // 未实现（状态栏）：v2 状态栏由宿主根面板底部自建，本接口仅为编译期占位。
    void SetStatusBar(wxWindow*) {}
};

class wxDialog : public wxTopLevelWindow {
public:
    wxDialog(wxWindow* parent, wxWindowID id, const wxString& title,
             const wxPoint& pos = wxDefaultPosition, const wxSize& size = wxDefaultSize,
             long style = wxDEFAULT_DIALOG_STYLE, const wxString& name = wxString())
        : wxTopLevelWindow(parent, id, title, pos, size, style, name) {}
    ~wxDialog() override {}
    int ShowModal();
    void EndModal(int retCode);
    bool IsModal() const { return modal_running_; }
    void SetReturnCode(int code) { modal_ret_ = code; }
    int GetReturnCode() const { return modal_ret_; }
    bool Show(bool show = true) override;
    bool try_close(bool force) override;
    bool modal_running_ = false;
    int modal_ret_ = 0;
};

class wxPopupWindow : public wxWindow {
public:
    wxPopupWindow(wxWindow* parent, int flags = wxBORDER_NONE);
    ~wxPopupWindow() override {}
    virtual void Popup(wxWindow* focus) { (void)focus; Show(true); }
    virtual void Dismiss() { Hide(); }
    bool is_popup() const { return true; }
};

class wxPopupTransientWindow : public wxPopupWindow {
public:
    wxPopupTransientWindow(wxWindow* parent, int flags = wxBORDER_NONE) : wxPopupWindow(parent, flags) {}
    ~wxPopupTransientWindow() override {}
    void Popup(wxWindow* focus = nullptr) override;
    void Dismiss() override;
};

class wxButton : public wxWindow {
public:
    wxButton(wxWindow* parent, wxWindowID id, const wxString& label,
             const wxPoint& pos = wxDefaultPosition, const wxSize& size = wxDefaultSize,
             long style = 0, const wxString& name = wxString())
        : wxWindow(parent, id, pos, size, style, name) { label_ = label; }
    wxSize DoGetBestSize() const override;
    void paint_compat(wxDC& dc) override;
    bool default_event(wxEvent& ev) override;
};

class wxStaticText : public wxWindow {
    int wrap_ = 0;
public:
    wxStaticText(wxWindow* parent, wxWindowID id, const wxString& label,
                 const wxPoint& pos = wxDefaultPosition, const wxSize& size = wxDefaultSize,
                 long style = 0, const wxString& name = wxString())
        : wxWindow(parent, id, pos, size, style, name) { label_ = label; }
    void Wrap(int width);
    void SetLabel(const wxString& s) override { wrap_ = 0; wxWindow::SetLabel(s); }
    wxSize DoGetBestSize() const override;
    void paint_compat(wxDC& dc) override;
    int wrap_text() const { return wrap_; }
};

class wxStaticBitmap : public wxWindow {
    wxBitmap bitmap_;
public:
    wxStaticBitmap(wxWindow* parent, wxWindowID id, const wxBitmap& bitmap,
                   const wxPoint& pos = wxDefaultPosition, const wxSize& size = wxDefaultSize,
                   long style = 0, const wxString& name = wxString())
        : wxWindow(parent, id, pos, size, style, name), bitmap_(bitmap) {}
    void SetBitmap(const wxBitmap& b);
    wxBitmap GetBitmap() const { return bitmap_; }
    wxSize DoGetBestSize() const override;
    void paint_compat(wxDC& dc) override;
};

class wxTextCtrl : public wxWindow {
public:
    wxString value_;
    int ins_ = 0;
    int sel_ = 0; // 选区锚点（与 ins_ 一起形成选择区间）
    wxTextCtrl(wxWindow* parent, wxWindowID id, const wxString& value,
               const wxPoint& pos = wxDefaultPosition, const wxSize& size = wxDefaultSize,
               long style = 0, const wxString& name = wxString());
    wxString GetValue() const { return value_; }
    void SetValue(const wxString& v);
    void ChangeValue(const wxString& v);
    int GetInsertionPoint() const { return ins_; }
    void SetInsertionPoint(int pos);
    void SetInsertionPointEnd() { SetInsertionPoint(static_cast<int>(value_.length())); }
    void GetSelection(long* from, long* to) const;
    void SetSelection(long from, long to);
    void SelectAll() { SetSelection(0, static_cast<long>(value_.length())); }
    void SelectNone() { int p = ins_; SetSelection(p, p); }
    int selection_start() const { return std::min(ins_, sel_); }
    int selection_end() const { return std::max(ins_, sel_); }
    void WriteText(const wxString& t);
    void AppendText(const wxString& t) { WriteText(t); }
    // ---- 输入法预编辑（组字中、尚未提交的串）----
    // 由平台层从 SDL_EVENT_TEXT_EDITING 写入；宿主控件负责绘制（多数宿主用「隐藏承接器 +
    // 自绘」的形态，所以这里只存状态，不画）。提交（TEXT_INPUT）前必须清空，否则会出现
    // 「预编辑串被当成正文插一次、提交后又插一次」的重复插入。
    const wxString& GetPreedit() const { return preedit_; }
    bool HasPreedit() const { return !preedit_.empty(); }
    int GetPreeditCaret() const { return preedit_caret_; }
    void SetPreedit(const wxString& text, int caret);
    void ClearPreedit();
    std::function<void()> on_preedit_change;   // 预编辑串/组字位置变化，宿主据此重绘
    bool replace_selection(const wxString& t);
    void fire_text();
    wxSize DoGetBestSize() const override;
    void paint_compat(wxDC& dc) override;
    bool default_event(wxEvent& ev) override;
    void on_focus(bool got) override;
private:
    void clamp_selection();
    wxString preedit_;
    int preedit_caret_ = 0;   // 组字光标在 preedit_ 内的字符下标
};
// 无输入法环境（自动化采帧/测试）下注入组字与提交：走与 SDL_EVENT_TEXT_EDITING /
// TEXT_INPUT 完全相同的代码路径，用来验证绘制与「不重复插入」而不必真的敲输入法。
void wxInjectTextEditing(wxTextCtrl* tc, const wxString& preedit, int caret);
void wxInjectTextCommit(wxTextCtrl* tc, const wxString& text);

class wxSplitterWindow : public wxWindow {
    wxWindow* win1_ = nullptr;
    wxWindow* win2_ = nullptr;
    int sash_ = 220;
    bool split_ = false;
public:
    wxSplitterWindow(wxWindow* parent, wxWindowID id = wxID_ANY,
                     const wxPoint& pos = wxDefaultPosition, const wxSize& size = wxDefaultSize,
                     long style = 0, const wxString& name = wxString())
        : wxWindow(parent, id, pos, size, style, name) {}
    bool SplitVertically(wxWindow* w1, wxWindow* w2, int sashPosition = 0);
    bool Initialize(wxWindow* w);
    bool Unsplit(wxWindow* toRemove = nullptr);
    bool IsSplit() const { return split_; }
    void SetSashPosition(int pos) { sash_ = pos; Layout(); }
    int GetSashPosition() const { return sash_; }
    wxWindow* GetWindow1() const { return win1_; }
    wxWindow* GetWindow2() const { return win2_; }
    void Layout() override;
    wxSize DoGetBestSize() const override;
    bool default_event(wxEvent& ev) override;
};

class wxSimplebook : public wxWindow {
    std::vector<wxWindow*> pages_;
    int selection_ = -1;
public:
    wxSimplebook(wxWindow* parent, wxWindowID id = wxID_ANY,
                 const wxPoint& pos = wxDefaultPosition, const wxSize& size = wxDefaultSize,
                 long style = 0, const wxString& name = wxString())
        : wxWindow(parent, id, pos, size, style, name) {}
    bool AddPage(wxWindow* page, const wxString& text = wxEmptyString, bool select = false, int imageId = -1);
    wxWindow* GetPage(size_t n) const { return n < pages_.size() ? pages_[n] : nullptr; }
    size_t GetPageCount() const { return pages_.size(); }
    wxString GetPageText(size_t n) const { (void)n; return wxEmptyString; }
    bool SetPageText(size_t, const wxString&) { return true; }
    int GetSelection() const { return selection_; }
    int ChangeSelection(size_t n) { SetSelection(n); return selection_; }
    void SetSelection(int n);
    int GetCurrentPage() { return selection_; }
    bool DeletePage(size_t n);
    bool DeleteAllPages();
};

// 事件派发内部辅助
namespace plat {
    bool window_handle_key_default(wxWindow* w, wxKeyEvent& ke);

    // ---- 直写落屏（阅读画布快速通道，跳过软件画布往返）----
    bool direct_present_eligible(wxWindow* w);
} // namespace plat

namespace plat {
    // 上一帧 paint_toplevel 总耗时（ms）：合成+子窗绘制+上屏全过程，SR_PAINT_STATS 用。
    extern double last_toplevel_ms;
    extern long long paint_count;   // SR_LOOP_STATS：paint_toplevel 调用次数
    // 直写落屏（direct_present_rgb）最近一次的分段（ms）：lock / RGB→表面转换 / 上传。
    // App 侧 SR_PAINT_STATS 会把它们并进 present 那一行，用于判断 present 花在转换还是上传。
    extern double last_direct_lock_ms;
    extern double last_direct_conv_ms;
    extern double last_direct_upd_ms;
    // 本帧子窗遍历 + 裁剪 + 背景（= tree 段减去各子窗 paint 事件累计）。
    extern double last_tree_walk_ms;
    // 本帧实际参与绘制的子窗节点数（walk 的规模口径：walk / nodes = 每节点框架开销）。
    extern int last_tree_nodes;
    // 本帧全部节点背景填充耗时（µs）：walk 的一部分；SR_PAINT_BGFILL=always 时回到旧值。
    extern double last_tree_fill_us;
    // 把顶层窗口当前表面（= 用户所见合成结果）存成 PNG：像素等价回归用。
    bool dump_window_png(wxWindow* w, const std::string& utf8_path);
    // 同上，但保留 alpha（弹层圆角「角部真透明」的唯一可观测证据）。
    bool dump_window_png_alpha(wxWindow* w, const std::string& utf8_path);
    // 诊断分组：标记下一帧为「跳转帧」（远跳/采纳），便于从稳态帧里剔除。
    void mark_jump_frame();
} // namespace plat

namespace plat {
    bool direct_present_rgb(wxWindow* w, const unsigned char* rgb, int wpx, int hpx);
    void direct_present_commit(wxWindow* w);

    // ---- SIMP-34 判据 B：真上屏时间戳（不涉及任何表面搬移/像素副本）----
    // 最近一次「落到窗口表面」的单调时钟时刻（ms；0 = 从未落屏）。与 HostScroll 的
    // smooth_now_ms 同一时钟（steady_clock since epoch ms），可直接相减。
    extern double last_present_done_ms;
    // 阻塞到本帧真正呈现（SDL_SyncWindow），完成后刷新 last_present_done_ms。
    // SR_NO_PRESENT_SYNC=1 时 no-op（对照臂）。SR_PRESENT_SYNC=1 才启用（默认关：
    // 阻塞会把帧时间拉长，只用于测量臂）。
    void present_sync_now(wxWindow* w);
} // namespace plat

#endif // SR_SDLCOMPAT_WINDOW_H
