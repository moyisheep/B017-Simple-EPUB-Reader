#pragma once
// wxWidgets UI 壳（M3）：第二可执行入口 app_wx。
// 客户区 = 单个原生子面板（wxPanel 的 HWND）挂渲染宿主（RenderHost）；
// 菜单栏用 wxMenu 按 resource.rc 同一套 IDM_* ID 重建；
// 旧 main.cpp / MainWindow.cpp 不参与本目标编译，壳层负责补齐全局对象定义与命令分派。
#include <wx/frame.h>
#include <wx/app.h>
#include <wx/panel.h>
#include <vector>

class MainFrame : public wxFrame
{
public:
    MainFrame();
    // 在窗口 Realize 后调用：创建状态栏、渲染宿主、管线对象
    void InitializeHost();

private:
    // 布局：把面板铺满客户区，再以面板客户区矩形调 resize_render_host
    void OnFrameSize(wxSizeEvent& e);
    void OnClose(wxCloseEvent& e);
    // 菜单/快捷键统一入口：按 IDM_* 分派（与旧 MainWindow.cpp WM_COMMAND 同款）
    void OnMenu(wxCommandEvent& e);
    void OnContextMenu(wxContextMenuEvent& e);
    // 键盘：frame 级 CHAR_HOOK 统一处理 F1/方向键/PgUp/PgDn（覆盖子面板获得焦点时）
    void OnCharHook(wxKeyEvent& e);
    void HandleCommand(int id);
    // M4-A：偏好设置对话框（wxDialog + wxNotebook，三个 Tab；确定=逐项应用）
    void ShowPreferences();
    // 菜单勾选/启用统一走 wxMenuBar（旧 Win32 CheckMenuItem 在 wx 菜单上不可靠）
    void Check(int id, bool on);
    void EnableItem(int id, bool on);
    // 按 g_cfg 全量同步菜单勾选/启用状态（替代 Tools.cpp 的 CheckAllMenuItem）
    void SyncMenuState();
    // 显示/隐藏菜单栏（IDM_TOGGLE_MENUBAR_WINDOW）
    void ShowMenuBar(bool show);
    // 语言切换后重建菜单（走 lang::tr_or）
    void RebuildMenus();
    // 面板尺寸重排渲染宿主（等价旧 PostMessage(g_hWnd, WM_SIZE, 0, 0)）
    void LayoutHost();

    wxPanel* m_panel = nullptr;
    bool     m_hostReady = false;
    // C4 沉浸模式：F11 全屏 + 隐藏全部 chrome（Esc 退出；原显隐状态恢复，不落盘）
    bool     m_immersive = false;
    int      m_savedTOC = 1, m_savedStatus = 1, m_savedScroll = 1, m_savedMenu = 1;
    void ToggleImmersive();
    // D1 书签：当前书签列表缓存（RebuildMenus 构建跳转项）
    struct BmEntry { long long id; int spine; int offset; std::wstring label; };
    std::vector<BmEntry> m_bookmarks;
    void*    m_hMenu = nullptr;   // 原生菜单句柄（HMENU）：隐藏/恢复菜单栏时复用

#ifdef __WXMSW__
    // 渲染管线后台线程以自定义消息通知 g_hWnd（本框架 HWND）：
    // WM_EPUB_PARSED / WM_LOAD_ERROR / WM_EPUB_CACHE_UPDATED / WM_EPUB_OPEN / WM_DROPFILES
    // 在此拦截并转调 RenderHost 回调（与旧 MainWindow WndProc 同款）。
    WXLRESULT MSWWindowProc(WXUINT msg, WXWPARAM wp, WXLPARAM lp) override;
#endif
};

class SimpleReaderApp : public wxApp
{
public:
    bool OnInit() override;
    int  OnExit() override;
};
