#pragma once

class wxWindow;

// B3 #37：字体选择对话框（代码构建的 wxDialog + 列表 + 实时预览勾选）。
// 返回选中字体序号 idx+1；取消（或未选中）返回 0。语义对齐原 DialogBoxParam/FontDlgProc。
int ChooseFontDialog(wxWindow* parent);
