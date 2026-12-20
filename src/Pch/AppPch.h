// App 层（app_wx）预编译头。
//
// 本文件不声明任何东西：它是编译速度设施，不是接口。
// 只收录「变更频率低、几乎每个 App TU 都要」的头 —— 实测 21 个 App TU 每个都要
// 重新解析 wxWidgets 兼容层 + litehtml 渲染项 + stb/lunasvg + STL，重复成本远大于
// 一次预编译。App 层聚合头 HostInternal.h **进**此文件（见下方注释里的实测理由）。
#pragma once

// wxWidgets 兼容层（src/Platform/SdlCompat/wx，SDL3 实现）
#include <wx/wxprec.h>
#include <wx/app.h>
#include <wx/frame.h>
#include <wx/panel.h>
#include <wx/sizer.h>
#include <wx/image.h>
#include <wx/bitmap.h>
#include <wx/dcclient.h>
#include <wx/dcmemory.h>
#include <wx/dcbuffer.h>
#include <wx/dcscreen.h>
#include <wx/filedlg.h>
#include <wx/dirdlg.h>
#include <wx/font.h>
#include <wx/menu.h>
#include <wx/timer.h>
#include <wx/utils.h>
#include <wx/display.h>
#include <wx/settings.h>
#include <wx/stdpaths.h>
#include <wx/textctrl.h>
#include <wx/simplebook.h>
#include <wx/scrolbar.h>
#include <wx/filename.h>
#include <wx/clipbrd.h>
#include <wx/dataobj.h>
#include <wx/dnd.h>
#include <wx/event.h>
#include <wx/window.h>
#include <wx/dialog.h>
#include <wx/popupwin.h>

// 标准库
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// App 层聚合头：21 个 TU 里 17 个直接包含它，其余经它间接依赖。
// 实测：把它留在 TU 里（不进 PCH）时，改它与改 .cpp 一样贵（每 TU 约 9 s，21 个 TU 串行
// 190 s）；放进 PCH 后改它只付一次「预编译头重建」，21 个 TU 的编译降到 1–3 s 级。
#include "HostInternal.h"

// 高频第三方（App 层 21 个 TU 的共同依赖）
#include <litehtml/document.h>
#include <litehtml/render_item.h>
#include <litehtml/el_text.h>
#include <stb_image.h>
#include <lunasvg.h>
