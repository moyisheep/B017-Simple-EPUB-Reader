// SdlCompat 杂项：菜单 / wxApp / 命令行 / 剪贴板 / 显示 / 工具 / 路径 / 对话框 / 日志。
#pragma once
#ifndef SR_SDLCOMPAT_MISC_H
#define SR_SDLCOMPAT_MISC_H

#include "sr_base.h"
#include "sr_events.h"
#include "sr_window.h"
#include <list>

// ---------------------------------------------------------------------------
// 菜单
// ---------------------------------------------------------------------------
class wxMenu;

class wxMenuItemList;
class SrMenuNodeIter;

class wxMenuItem {
public:
    wxMenu* menu_ = nullptr;
    int id_ = wxID_ANY;
    wxString label_;
    int kind_ = wxITEM_NORMAL;
    wxMenu* submenu_ = nullptr;
    bool checked_ = false;
    bool enabled_ = true;
    bool separator_ = false;

    wxMenuItem(wxMenu* parentMenu, int id, const wxString& text,
               const wxString& help = wxEmptyString, int kind = wxITEM_NORMAL,
               wxMenu* subMenu = nullptr);
    ~wxMenuItem();

    int GetId() const { return id_; }
    wxString GetItemLabel() const { return label_; }
    void SetItemLabel(const wxString& text) { label_ = text; }
    static wxString GetLabelText(const wxString& text);
    wxString GetItemLabelText() const { return GetLabelText(label_); }
    bool IsSeparator() const { return separator_; }
    int GetKind() const { return kind_; }
    bool IsCheckable() const { return kind_ == wxITEM_CHECK || kind_ == wxITEM_RADIO; }
    bool IsChecked() const { return checked_; }
    void Check(bool check = true);
    void Enable(bool enable = true) { enabled_ = enable; }
    bool IsEnabled() const { return enabled_; }
    wxMenu* GetSubMenu() const { return submenu_; }

    // 兼容 wxNode 语义：迭代器 it->GetData()/it->GetNext() 经 operator-> 链到这里
    wxMenuItem* GetData() const { return const_cast<wxMenuItem*>(this); }
    SrMenuNodeIter GetNext() const;
};

class wxMenuItemList {
public:
    std::list<wxMenuItem*> items_;
    using compatibility_iterator = SrMenuNodeIter;
    SrMenuNodeIter GetFirst();
    SrMenuNodeIter GetFirst() const;
    bool IsEmpty() const { return items_.empty(); }
    size_t GetCount() const { return items_.size(); }
};

// wxNode 语义迭代器：GetData/GetNext + operator->（链到 wxMenuItem 数据访问）
class SrMenuNodeIter {
public:
    std::list<wxMenuItem*>::iterator it_;
    std::list<wxMenuItem*>* list_ = nullptr;
    SrMenuNodeIter() {}
    SrMenuNodeIter(std::list<wxMenuItem*>::iterator it, std::list<wxMenuItem*>* l)
        : it_(it), list_(l) {}
    operator bool() const { return list_ && it_ != list_->end(); }
    wxMenuItem* GetData() const { return (list_ && it_ != list_->end()) ? *it_ : nullptr; }
    wxMenuItem* operator->() const { return GetData(); }
    SrMenuNodeIter GetNext() const {
        if (!list_ || it_ == list_->end()) return SrMenuNodeIter();
        auto n = it_;
        ++n;
        return SrMenuNodeIter(n, list_);
    }
    SrMenuNodeIter& operator++() {
        if (list_ && it_ != list_->end()) ++it_;
        return *this;
    }
};

inline SrMenuNodeIter wxMenuItemList::GetFirst() { return SrMenuNodeIter(items_.begin(), &items_); }
inline SrMenuNodeIter wxMenuItemList::GetFirst() const {
    return SrMenuNodeIter(const_cast<std::list<wxMenuItem*>&>(items_).begin(),
                          const_cast<std::list<wxMenuItem*>*>(&items_));
}

class wxMenu : public wxEvtHandler {
public:
    wxMenuItemList items_;
    wxMenu();
    ~wxMenu() override;

    wxMenuItem* Append(int id, const wxString& label = wxEmptyString,
                       const wxString& help = wxEmptyString, wxMenuItem** last = nullptr);
    wxMenuItem* AppendCheckItem(int id, const wxString& label,
                                const wxString& help = wxEmptyString);
    wxMenuItem* AppendRadioItem(int id, const wxString& label,
                                const wxString& help = wxEmptyString);
    wxMenuItem* AppendSeparator();
    wxMenuItem* AppendSubMenu(wxMenu* submenu, const wxString& label,
                              const wxString& help = wxEmptyString);
    wxMenuItem* Append(wxMenuItem* item);
    void Destroy(wxMenuItem* item);
    wxMenuItemList& GetMenuItems() { return items_; }
    const wxMenuItemList& GetMenuItems() const { return items_; }
    size_t GetMenuItemCount() const { return items_.items_.size(); }
    void Enable(int id, bool enable) {
        for (wxMenuItem* it : items_.items_) {
            if (it && it->GetId() == id) it->Enable(enable);
        }
    }

private:
    wxMenuItem* AddItem(wxMenuItem* item);
};

class wxMenuBar : public wxEvtHandler {
public:
    struct Entry {
        wxMenu* menu = nullptr;
        wxString label;
    };
    std::vector<Entry> menus_;
    wxMenuBar() {}
    ~wxMenuBar() override;
    bool Append(wxMenu* menu, const wxString& title);
    size_t GetMenuCount() const { return menus_.size(); }
    wxMenu* GetMenu(size_t i) const { return i < menus_.size() ? menus_[i].menu : nullptr; }
    wxString GetMenuLabel(size_t i) const { return i < menus_.size() ? menus_[i].label : wxEmptyString; }
    wxString GetMenuLabelText(size_t i) const;
    wxMenuItem* FindItem(int id, wxMenu** menu = nullptr) const;
    void Show(bool = true) {}
    wxWindow* GetParent() const { return nullptr; }
};

struct wxAcceleratorEntry {
    int flags_ = 0;
    int keyCode_ = 0;
    int cmd_ = 0;
    wxAcceleratorEntry(int flags = 0, int keyCode = 0, int cmd = 0)
        : flags_(flags), keyCode_(keyCode), cmd_(cmd) {}
    int GetFlags() const { return flags_; }
    int GetKeyCode() const { return keyCode_; }
    int GetCommand() const { return cmd_; }
    void Set(int flags, int keyCode, int cmd) { flags_ = flags; keyCode_ = keyCode; cmd_ = cmd; }
};

class wxAcceleratorTable {
public:
    std::vector<wxAcceleratorEntry> entries_;
    wxAcceleratorTable() {}
    wxAcceleratorTable(int n, const wxAcceleratorEntry* entries) {
        if (entries && n > 0) entries_.assign(entries, entries + n);
    }
};

// ---------------------------------------------------------------------------
// 命令行
// ---------------------------------------------------------------------------
enum {
    wxCMD_LINE_PARAM_OPTIONAL = 0x01,
    wxCMD_LINE_PARAM_MULTIPLE = 0x02,
    wxCMD_LINE_VAL_STRING = 0x02,
};

class wxCmdLineParser {
public:
    struct ParamSpec {
        wxString name;
        int type = wxCMD_LINE_VAL_STRING;
        int flags = 0;
    };
    std::vector<ParamSpec> specs_;
    std::vector<wxString> params_;
    bool AddParam(const wxString& name, int type = wxCMD_LINE_VAL_STRING, int flags = 0) {
        specs_.push_back(ParamSpec{name, type, flags});
        return true;
    }
    bool Parse(int argc, wchar_t** argv);
    size_t GetParamCount() const { return params_.size(); }
    wxString GetParam(size_t i) const { return i < params_.size() ? params_[i] : wxEmptyString; }
};

// ---------------------------------------------------------------------------
// 剪贴板
// ---------------------------------------------------------------------------
class wxDataObject {
public:
    virtual ~wxDataObject() {}
};
class wxTextDataObject : public wxDataObject {
    wxString text_;
public:
    wxTextDataObject() {}
    explicit wxTextDataObject(const wxString& t) : text_(t) {}
    void SetText(const wxString& t) { text_ = t; }
    wxString GetText() const { return text_; }
};
class wxClipboard {
public:
    bool Open();
    void Close();
    bool IsOpened() const { return open_; }
    void Clear();
    bool SetData(wxDataObject* data);
    bool GetData(wxDataObject& data);
    bool IsSupported(int format);
private:
    bool open_ = false;
};

// ---------------------------------------------------------------------------
// 应用
// ---------------------------------------------------------------------------
class wxApp : public wxEvtHandler {
public:
    enum class Appearance { Light = 0, Dark = 1 };
    enum class AppearanceResult { Ok = 0, CannotChange = 1 };

    wxApp();
    ~wxApp() override;
    virtual bool OnInit();
    virtual int OnExit();
    virtual void OnInitCmdLine(wxCmdLineParser& parser);
    virtual bool OnCmdLineParsed(wxCmdLineParser& parser);
    virtual bool OnExceptionInMainLoop();

    AppearanceResult SetAppearance(Appearance appearance);
    wxWindow* GetTopWindow() const { return top_window_; }
    void SetTopWindow(wxWindow* w) { top_window_ = w; }
    void ExitMainLoop();
    void Yield(bool onlyIfNeeded = false);
    wxString GetAppName() const { return app_name_; }
    void SetAppName(const wxString& n) { app_name_ = n; }
    int GetArgc() const { return argc_; }
    wchar_t** GetArgv() const { return argv_; }

    int argc_ = 0;
    wchar_t** argv_ = nullptr;
    wxWindow* top_window_ = nullptr;
    bool exit_main_loop_ = false;
    wxString app_name_;
};

extern wxApp* wxTheApp;
extern wxClipboard* wxTheClipboard;

// ---------------------------------------------------------------------------
// 显示 / 工具 / 路径
// ---------------------------------------------------------------------------
class wxDisplay {
public:
    int index_ = 0;
    explicit wxDisplay(int index = 0) : index_(index) {}
    static size_t GetCount();
    static int GetFromPoint(const wxPoint& pt);
    static int GetFromWindow(const wxWindow* win);
    wxRect GetGeometry() const;
    wxRect GetClientArea() const;
};

class wxStandardPaths {
public:
    static wxStandardPaths& Get();
    wxString GetExecutablePath() const;
};

class wxFileName {
    wxString path_;
public:
    explicit wxFileName(const wxString& path = wxEmptyString) : path_(path) {}
    wxString GetPath() const;
    wxString GetFullName() const;
    static bool FileExists(const wxString& path);
};

struct wxLongLong {
    long long v_ = 0;
    wxLongLong() {}
    explicit wxLongLong(long long v) : v_(v) {}
    long long GetValue() const { return v_; }
    operator long long() const { return v_; }
};

class wxLocale {
public:
    wxLocale() {}
    bool Init(int language = wxLANGUAGE_DEFAULT, int flags = 0, const wxString& = wxEmptyString);
};

class wxLogNull {
public:
    wxLogNull() {}
    ~wxLogNull() {}
};

// ---------------------------------------------------------------------------
// 对话框 / 颜色
// ---------------------------------------------------------------------------
class wxColourData {
    wxColour colour_;
public:
    void SetColour(const wxColour& c) { colour_ = c; }
    wxColour GetColour() const { return colour_; }
    bool GetChooseFull() const { return false; }
    void SetChooseFull(bool) {}
};

class wxColourDialog {
public:
    wxColourDialog(wxWindow* parent, wxColourData* data = nullptr);
    int ShowModal();
    wxColourData& GetColourData() { return data_; }
private:
    wxWindow* parent_ = nullptr;
    wxColourData data_;
};

class wxFileDialog {
public:
    wxFileDialog(wxWindow* parent, const wxString& title,
                 const wxString& defaultDir = wxEmptyString,
                 const wxString& defaultFile = wxEmptyString,
                 const wxString& wildcard = wxEmptyString,
                 long style = wxFD_OPEN | wxFD_FILE_MUST_EXIST);
    int ShowModal();
    wxString GetPath() const { return path_; }
    wxString GetFilename() const;
    wxWindow* parent_ = nullptr;
    wxString title_, defaultDir_, defaultFile_, wildcard_;
    long style_ = 0;
    wxString path_;
};

class wxDirDialog {
public:
    wxDirDialog(wxWindow* parent, const wxString& message,
                const wxString& defaultPath = wxEmptyString, long style = wxDD_DEFAULT_STYLE);
    int ShowModal();
    wxString GetPath() const { return path_; }
    wxWindow* parent_ = nullptr;
    wxString message_, defaultPath_;
    long style_ = 0;
    wxString path_;
};

int wxMessageBox(const wxString& message, const wxString& caption = wxEmptyString,
                 int style = wxOK, wxWindow* parent = nullptr);

// ---------------------------------------------------------------------------
// 自由函数
// ---------------------------------------------------------------------------
void wxMilliSleep(unsigned long milliseconds);
wxPoint wxGetMousePosition();
bool wxGetKeyState(int key);
wxLongLong wxGetLocalTimeMillis();
wxSize wxGetDisplaySize();
wxWindow* wxGetTopLevelParent(wxWindow* w);
wxWindow* wxGetActiveWindow();
bool wxLaunchDefaultApplication(const wxString& document);
bool wxLaunchDefaultBrowser(const wxString& url);
void wxInitAllImageHandlers();

typedef void (*wxAssertHandler_t)(const wxString& file, int line, const wxString& func,
                                  const wxString& cond, const wxString& msg);
void wxSetAssertHandler(wxAssertHandler_t handler);
// 主循环捕获到异常时回调（宿主用它落面包屑：崩溃/异常都必须留下最后几条操作）。
typedef void (*wxMainLoopExceptionHandler_t)();
void wxSetMainLoopExceptionHandler(wxMainLoopExceptionHandler_t handler);
void wxLogError(const wxString& msg);
template <class T, class... Rest>
void wxLogError(const wxString& fmt, const T& first, const Rest&... rest) {
    wxLogError(wxString::Format(fmt, first, rest...));
}

class wxControlBase {
public:
    static wxString Ellipsize(const wxString& label, const wxDC& dc, int mode, int maxWidth);
};

inline void wxYield() { if (wxTheApp) wxTheApp->Yield(); }

// 由 wxIMPLEMENT_APP 定义
wxApp* wxCreateApp();
int wxEntry(int argc, wchar_t** argv);

#define wxIMPLEMENT_APP(appname) \
    wxApp* wxCreateApp() { return new appname(); }

#endif // SR_SDLCOMPAT_MISC_H
