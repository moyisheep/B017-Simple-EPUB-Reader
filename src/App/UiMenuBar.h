#pragma once

// ============================================================
// UiMenuBar.h —— 自绘菜单栏 + 主题化菜单弹层（替代原生 wxMenuBar 外观）
//
// 数据源仍是壳层构建的 wxMenuBar / wxMenu 树：勾选与单选状态、最近书目
// 动态子菜单、快捷键右列全部沿用既有同步链路，本组件只负责把树画成
// 跟随 theme::current() 的顶栏与下拉。条目点击合成 wxEVT_MENU：
//   - 主菜单：交给顶层窗口（frame 上的 BindMenuHandlers 统一处理）；
//   - 右键菜单：交给 wxMenu 自身的事件处理器（现有 menu.Bind 原样生效）。
// 弹层为非模态（点外关闭、Esc 关闭、键盘上下/左右/Enter 导航）。
// 颜色全部取主题 token；零平台专有 API。
// ============================================================

#include <wx/menu.h>
#include <wx/panel.h>
#include <wx/weakref.h>

#include <functional>
#include <string>
#include <vector>

class UiMenuPopup;

namespace uimenu {

// 助记符：标签里 "(&F)"/"&File" 的字母（大写 ASCII）；无则 0。
// 供菜单栏与加速器表共用（Alt+字母打开对应顶级菜单）。
wxChar mnemonic_of(const wxString& raw);

// 在 anchor 的 screenPos 处展开 menu。takeOwnership=true 时由弹层在关闭后
// 销毁 menu（右键菜单请用堆分配并传 true；主菜单树归 wxMenuBar 所有传 false）。
void popup(wxWindow* anchor, wxMenu* menu, const wxPoint& screenPos,
           bool takeOwnership = false);

// 关闭当前打开的弹层（如弹层的菜单树即将被重建/销毁时调用）。
void close_all();

#if defined(SR_ENABLE_TEST_HOOKS) && SR_ENABLE_TEST_HOOKS
// 测试探针（仅取证构建）：把最深层弹层画到内存 DC 并存 PNG。本机桌面抓图不可用，
// 弹层是独立顶层窗口，只能从自己的 client DC 合成。返回是否写盘成功。
// 产品构建里这个函数整体不存在（SR_ENABLE_TEST_HOOKS 由 CMake 只在 hooks=ON 时定义）。
bool save_probe(const char* utf8Path);
// 根弹层窗口本身（圆角/透明取证用：需要拿顶层窗口表面，不是 client DC 合成）。
wxWindow* root_popup_window();
std::string live_state();      // 存活弹层一屏状态（含孤儿）
bool hover_root_row(int row);  // 对根弹层第 row 行按「悬停」处理
wxRect last_switch_old();      // 上一次切换前的弹层矩形（屏幕坐标）
#endif

} // namespace uimenu

class UiMenuBar : public wxPanel {
public:
    explicit UiMenuBar(wxWindow* parent);

    // 语言切换重建 wxMenuBar 后重挂模型（标题、勾选态全部现读）。
    void SetModel(wxMenuBar* bar);
    // 打开 / 同索引再按关闭第 index 个顶级菜单。
    void ToggleMenu(int index);
    void OpenMenu(int index);
    void CloseMenu();
    bool MenuOpen() const { return m_popup != nullptr; }
    void FocusBar();

    // 屏幕坐标命中顶级标签（弹层展开时鼠标回移到顶栏用）；-1 未命中。
    int HitTest(const wxPoint& screenPt) const;
    // Alt+助记键：返回该字母对应的顶级菜单索引；-1 未命中。
    int MnemonicIndex(wxChar upper) const;

    // 弹层展开前回调（壳层注入 RefreshMenuChecks 与最近书目重建）。
    std::function<void(wxMenu*)> OnBeforeOpen;
    // 顶栏聚焦时的功能键回交（F1-F12 等）：壳层按快捷键定义表匹配并派发命令。
    void SetGlobalKeySink(std::function<bool(wxKeyEvent&)> fn) { m_globalKeySink = std::move(fn); }
    void ApplyTheme() { Refresh(false); }

    // 助记符显隐（spec §13）：标签里的 "(&F)" 默认**不画**，只在按住 Alt、顶栏有焦点、
    // 或某个菜单已展开时显示，并在助记字母下画 1 DIP 下划线（Win10/11 惯例）。
    bool MnemonicVisible() const;
    void SetMnemonicVisibleForProbe(bool on);   // 探针强制打开（与真实路径同一段绘制）

    // 取证：顶栏几何与文案（DIP / 未缩放前的值），供「高 28、无 (F)、显示 4 项」核对。
    std::string ProbeBar() const;

protected:
    wxSize DoGetBestSize() const override;

private:
    struct Entry {
        wxString text;         // 常态文案（助记符已剥掉）
        wxString mnText;       // 助记态文案（"文件(F)"；无括号形式时与 text 同）
        int mnIndex = -1;      // mnText 里助记字母的字符下标（-1 = 无下划线）
        wxChar mnemonic = 0;   // 大写 ASCII，0 表示无
        wxRect rect;
    };

    void Rebuild();
    void SyncMnemonicVisual();
    void OnPaint(wxPaintEvent& e);
    void OnDown(wxMouseEvent& e);
    void OnMotion(wxMouseEvent& e);
    void OnLeave(wxMouseEvent& e);
    void OnKey(wxKeyEvent& e);
    void OnSize(wxSizeEvent& e);
    void PopupClosed();

    wxMenuBar* m_bar = nullptr;
    std::vector<Entry> m_entries;
    int m_hover = -1;
    int m_open = -1;
    bool m_mnForced = false;   // 探针开关：只加不减，真实触发条件仍在 MnemonicVisible()
    bool m_mnShown = false;    // 上一帧的助记态（只在翻转时请求重画）
    wxWeakRef<wxWindow> m_keyWatch;   // 已挂按键监听的顶层窗口
    UiMenuPopup* m_popup = nullptr;
    std::function<bool(wxKeyEvent&)> m_globalKeySink;
};
