#pragma once
// ============================================================
// wx_portable_host.h —— 非 Windows 平台（Linux wxGTK3 / macOS）wxWidgets 阅读宿主
// 替代 Win32 HWND + D2D1 交换链，使用 wxSplitterWindow + wxTreeCtrl +
// render::SoftwareRenderTarget（wxPaintDC 上屏）驱动 BookFactory + litehtml。
// ============================================================
#if !defined(__WXMSW__)

#include <wx/window.h>
#include <string>

namespace ui_portable {

wxWindow* create_host(wxWindow* parent);
bool open_book(const std::wstring& path);
void layout_host();
void refresh_view();
void apply_theme_and_relayout();
void toggle_toc(bool show);
void scroll_by(int dy);
void page_delta(int delta);
void zoom_delta(float factor);
void zoom_reset();
void font_size_delta(int delta);

} // namespace ui_portable

#endif // !__WXMSW__
