// B3 #37：字体选择对话框——代码构建的 wxDialog（列表 + 实时预览勾选），
// 替代原 Win32 DialogBoxParam/FontPanel 模板（IDD_FONTDLG）。
// 函数体仅 Windows 壳编译（CMake WIN32 源集）；Linux 侧字体面板随 B5 面板迁移接入。
#include "FontPanel.h"

#include "SimpleContainer.h"   // g_cMain / FontItem / clear_font_cache
#include "VirtualDoc.h"         // g_vd / reload
#include "AppSettings.h"        // g_cfg
#include "ToolsWin.h"           // w2a（B3 #18：plat 层 UTF 转换）

#include <wx/dialog.h>
#include <wx/listbox.h>
#include <wx/checkbox.h>
#include <wx/button.h>
#include <wx/sizer.h>

int ChooseFontDialog(wxWindow* parent)
{
    const std::vector<FontItem> fontList = g_cMain ? g_cMain->getFontList() : std::vector<FontItem>{};

    wxDialog dlg(parent, wxID_ANY, _("选择字体"), wxDefaultPosition, wxSize(320, 420));

    auto* listBox = new wxListBox(&dlg, wxID_ANY, wxDefaultPosition, wxSize(300, 300),
                                  0, nullptr, wxLB_SINGLE);
    for (const auto& fi : fontList)
        listBox->Append(wxString(fi.displayName.c_str(), fi.displayName.size()));

    // 定位当前已启用字体（familyName 比对；原对话框默认选中第 0 项）
    int cur = 0;
    for (size_t i = 0; i < fontList.size(); ++i)
    {
        if (w2a(fontList[i].familyName) == g_cfg.font_name) { cur = static_cast<int>(i); break; }
    }
    if (!fontList.empty()) listBox->SetSelection(cur);

    auto* chkPreview = new wxCheckBox(&dlg, wxID_ANY, _("启用实时预览"));
    chkPreview->SetValue(g_cfg.enableFontRealtimePreview);

    auto* btnOk = new wxButton(&dlg, wxID_OK, _("确定"));
    auto* btnCancel = new wxButton(&dlg, wxID_CANCEL, _("取消"));

    auto* mainSizer = new wxBoxSizer(wxVERTICAL);
    mainSizer->Add(listBox, 1, wxEXPAND | wxALL, 8);
    mainSizer->Add(chkPreview, 0, wxALL, 8);
    auto* btnSizer = new wxBoxSizer(wxHORIZONTAL);
    btnSizer->AddStretchSpacer(1);
    btnSizer->Add(btnOk, 0, wxALL, 4);
    btnSizer->Add(btnCancel, 0, wxALL, 4);
    mainSizer->Add(btnSizer, 0, wxEXPAND | wxALL, 4);
    dlg.SetSizer(mainSizer);

    // 实时预览：勾选开启时，选择变化即写 g_cfg.font_name、清字体缓存并重排。
    listBox->Bind(wxEVT_LISTBOX, [&](wxCommandEvent&) {
        if (!g_cfg.enableFontRealtimePreview) return;
        const int sel = listBox->GetSelection();
        if (sel < 0 || sel >= static_cast<int>(fontList.size())) return;
        g_cfg.font_name = w2a(fontList[sel].familyName);
        if (g_cMain) g_cMain->clear_font_cache();
        if (g_vd) g_vd->reload();
    });
    chkPreview->Bind(wxEVT_CHECKBOX, [&](wxCommandEvent&) {
        g_cfg.enableFontRealtimePreview = chkPreview->GetValue();
    });

    if (dlg.ShowModal() != wxID_OK) return 0;

    const int sel = listBox->GetSelection();
    if (sel < 0 || sel >= static_cast<int>(fontList.size())) return 0;

    g_cfg.font_name = w2a(fontList[sel].familyName);
    if (g_vd) g_vd->reload();
    return sel + 1;   // 对齐原 EndDialog(idx+1) 语义；0 = 取消
}
