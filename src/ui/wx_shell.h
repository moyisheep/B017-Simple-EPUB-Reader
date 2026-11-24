#pragma once
// wxWidgets UI 壳（M3）：第二可执行入口 app_wx。
// 客户区 = 单个原生子面板（wxPanel 的 HWND）挂渲染宿主（RenderHost）；
// 菜单栏用 wxMenu 按 resource.rc 同一套 IDM_* ID 重建；
// 旧 main.cpp / MainWindow.cpp 不参与本目标编译，壳层负责补齐全局对象定义与命令分派。
#include <wx/frame.h>
#include <wx/app.h>
#include <wx/panel.h>
#include <wx/cmdline.h>
#include <wx/timer.h>
#include <vector>
#include <string>

class wxAuiNotebook;
class wxAuiNotebookEvent;
class wxStatusBar;

class MainFrame : public wxFrame
{
public:
    MainFrame();
    // 在窗口 Realize 后调用：创建状态栏、渲染宿主、管线对象
    void InitializeHost();
    // B3 #33：拖放入口公开包装（wxFileDropTarget 回调调用；内部走 OpenBookInTab）
    void OpenBookFromDrop(const std::wstring& path);

private:
    // 布局：把面板铺满客户区，再以面板客户区矩形调 resize_render_host
    void OnFrameSize(wxSizeEvent& e);
    void OnClose(wxCloseEvent& e);
    // 菜单/快捷键统一入口：按 IDM_* 分派（与旧 MainWindow.cpp WM_COMMAND 同款）
    void OnMenu(wxCommandEvent& e);
    void OnContextMenu(wxContextMenuEvent& e);
    // 键盘：frame 级 CHAR_HOOK 统一处理 F1/方向键/PgUp/PgDn（覆盖子面板获得焦点时）
    void OnCharHook(wxKeyEvent& e);
    // B3 #31：滚动动画 / 帧率定时器（wxEVT_TIMER，壳线程回调；函数体仍在 tools_win）
    void OnScrollAnimTimer(wxTimerEvent& e);
    void OnFrameRateTimer(wxTimerEvent& e);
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

    // ---------- S-1 阶段 1：快照多标签标签栏 ----------
    void SetupTabBar();                       // 构造 wxAuiNotebook + SimpleReaderTabArt，插入顶部 sizer
    void RebuildTabPages();                   // 从 g_cfg.tabs 重建空 page（启动恢复 / 关闭后重排）
    void OpenBookInTab(const std::wstring& path);  // 统一开书入口：复用已有标签或新建
    void ActivateTab(int idx, bool fromUser);     // 切换标签：保存当前快照 → open_book_path(目标)
    void SaveCurrentTabSnapshot();                // 把当前 g_vd 位置写入 g_cfg.tabs[m_activeTab]
    void CloseTabAt(int idx);                     // 关闭指定标签（最后一个 → 无书主页）
    void MarkTabUnsaved(int idx, bool unsaved);  // ● 未保存标记（位置变化后置位）
    void UpdateTabCaptions();                     // 按 ● 状态刷新标签标题
    void OnTabPageChanged(wxAuiNotebookEvent& e);
    void OnTabPageClose(wxAuiNotebookEvent& e);
    void OnTabMiddleDown(wxAuiNotebookEvent& e);
    void OnTabRightDown(wxAuiNotebookEvent& e);
    int  TabIndexForPath(const std::wstring& path) const;
    void CycleTab(int delta);                     // Ctrl+Tab / Ctrl+Shift+Tab

    wxAuiNotebook* m_tabs = nullptr;
    int   m_activeTab = -1;                       // g_cfg.tabs 中的索引；-1 = 无书
    int   m_contextTab = -1;                      // 标签右键菜单作用的目标索引
    bool  m_suppressTabEvent = false;             // 程序性 SetSelection 时抑制 PAGE_CHANGED
    std::vector<bool> m_tabUnsaved;               // 与 g_cfg.tabs 平行的 ● 标记

    wxPanel* m_panel = nullptr;
    wxStatusBar* m_status = nullptr;   // B3 #29：wxStatusBar（替代原生 STATUSCLASSNAME 窗）
    wxTimer m_scrollAnimTimer;          // B3 #31：滚动动画周期定时器（壳线程回调）
    wxTimer m_frameRateTimer;          // B3 #31：帧率周期定时器（壳线程回调）
    bool     m_hostReady = false;
    bool     m_hostStarted = false;   // 防重入：子窗口 wxEVT_CREATE 冒泡再次触发 InitializeHost
    // C4 沉浸模式：F11 全屏 + 隐藏全部 chrome（Esc 退出；原显隐状态恢复，不落盘）
    bool     m_immersive = false;
    int      m_savedTOC = 1, m_savedStatus = 1, m_savedScroll = 1, m_savedMenu = 1;
    void ToggleImmersive();
    // D1 书签：当前书签列表缓存（RebuildMenus 构建跳转项）
    struct BmEntry { long long id; int spine; int offset; std::wstring label; };
    std::vector<BmEntry> m_bookmarks;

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

    // 命令行带书（batch27，对齐 ui/wx_main_linux.cpp）：声明可选位置参数，
    // 使基类 wxCmdLineParser 不把 <book.epub> 判为 "Unexpected parameter"。
    void OnInitCmdLine(wxCmdLineParser& parser) override;
    bool OnCmdLineParsed(wxCmdLineParser& parser) override;

    std::vector<wxString> m_bookArgs;   // 命令行书路径（首个用于启动开书）
};
