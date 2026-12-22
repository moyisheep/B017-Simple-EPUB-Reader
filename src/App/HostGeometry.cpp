// SIMP-34 重构：从 HostContract.cpp 按域搬出的「视口几何与模式谓词」（纯搬移）。
//
// 只搬了没有跨块私有依赖的符号（跨块使用者清单见扫描脚本输出的 34 条 hazard；
// pan_x_available / click_turn_at / kZoomMin 等因被远处使用而**未搬**）。
// 块内文本一字未改。

#include "HostInternal.h"

#include <algorithm>
#include <cmath>

namespace ui_portable {


// 文档系可见视口尺寸（文档 CSS px）：客户端 DIP / zoom。D3 单一坐标口径。
float viewport_w_doc() {
    const int w = g_host.canvas ? std::max(1, g_host.canvas->GetClientSize().x) : 1;
    return std::max(1.0f, static_cast<float>(w) / std::max(0.25f, g_host.active->zoom));
}

float viewport_h_doc() {
    const int h = g_host.canvas ? std::max(1, g_host.canvas->GetClientSize().y) : 1;
    return std::max(1.0f, static_cast<float>(h) / std::max(0.25f, g_host.active->zoom));
}


// 分页设计 B：连续/分页正交轴（setting.toml [reading_view] continuous 为权威）。
// 与四模式自由组合；page_mode 只是本轴向既有 pg_*/scroll 链路的镜像。
bool continuous_active() {
    if (!g_host.active->viewPrefsLoaded) reading_prefs_reload();
    return g_host.active->viewPrefs.continuous;
}


// ============================================================
// 分页设计 B：Single（layout_mode=0）页维度几何门控
//
// 四模式 × 翻页轴组合语义（与 ReadingLayout.h「分页设计 B」注释同源）：
//   Single + Paged      → 当前页 contain 居中占满视口，视口只含这一页；翻页 ±1 spine。
//   Single + Continuous → 页按文档高度纵向无缝堆叠，跨 spine 滚动衔接（余量携带）。
//   Facing/Book/Comic   → 三条 spread 通道原样生效，本几何不介入；翻页仍整 spread。
// 门控限定：Single 布局 + 页族书（每 spine = 一页，非 FXL）+ 无竖排/双页修饰。
// 流式书的单页仍沿用既有 pg_* 视口切页口径（layout_w 文档高按视口切分）。
// ============================================================
bool single_page_geometry_active() {
    if (!g_host.active->viewPrefsLoaded) reading_prefs_reload();
    if (g_host.active->viewPrefs.layout_mode != 0) return false;
    if (!g_host.active->book || g_host.active->homeActive) return false;
    if (!g_host.active->book->is_paged() || g_host.active->book->is_fxl()) return false;
    if (reading_comic_spread_active() || reading_fxl_spread_active() ||
        reading_vertical_active() || reading_flow_spread_active()) return false;
    return true;
}


// ============================================================
// FXL 固定版式书的连续滚动（跨页纵向平铺）
//
// 旧实现把 FXL 同时排除在两条连续通道之外：single_page_geometry_active 只认
// is_paged（图像序列书），continuous_handoff_eligible 显式排除 is_fxl。于是
// "连续"开关对 FXL 书完全无效——页面按整页 contain 适配视口后 doc_h-vh≈0，
// 滚轮 dy 被钳回 0（scroll_by_impl 旧注释："其余连续态（FXL 等）沿用本章内钳制
// 旧行为"），真机表现为"连续滚动不起作用"。
//
// 本门控：FXL 书 + Single 布局 + 连续开启 + 无双页/竖排修饰 → 页按页宽缩放，
// 相邻页纵向平铺，滚轮跨页无缝衔接（复用 reading::cont 章带模型，与页族书同款，
// 章带坐标统一为文档 px：当前页 [0,cur_h)、下一页 [cur_h,cur_h+next_h)）。
// ============================================================
bool fxl_continuous_active() {
    if (!g_host.active->viewPrefsLoaded) reading_prefs_reload();
    if (!continuous_active()) return false;
    if (!g_host.active->book || g_host.active->homeActive) return false;
    if (!g_host.active->book->is_fxl()) return false;
    if (g_host.active->viewPrefs.layout_mode != 0) return false;   // 仅单页布局
    if (reading_fxl_spread_active() || reading_comic_spread_active() ||
        reading_vertical_active() || reading_flow_spread_active()) return false;
    return true;
}


// ============================================================
// FXL 单页翻页形态：FXL + 单页布局 + 未开连续 + 无双页/竖排修饰。
//
// 与 fxl_continuous_active 互补，二者覆盖 FXL 书的两种阅读形态。这个形态下
// 一个 spine 项就是一整页（版式固定、页内无滚动空间），所以翻页 = 换章（±1）。
// 旧实现没有这门控，page_delta 四条分支都不认它，落到末尾 scroll_by(±(vh-40))，
// 而整页 contain 适配后 doc_h-vh≈0 → 滚轮/翻页键/滚动条翻页全是空操作，真机
// 表现为「FXL 书停在第一页，只能靠目录跳」（19 本样本 100% 复现）。
// ============================================================
bool fxl_page_active() {
    if (!g_host.active->viewPrefsLoaded) reading_prefs_reload();
    if (!g_host.active->book || g_host.active->homeActive) return false;
    if (!g_host.active->book->is_fxl()) return false;
    if (fxl_continuous_active()) return false;
    if (g_host.active->viewPrefs.layout_mode != 0) return false;   // 仅单页布局
    if (reading_fxl_spread_active() || reading_comic_spread_active() ||
        reading_vertical_active() || reading_flow_spread_active()) return false;
    return true;
}


// ------ 输入与键位（键位派发 / Esc 链 / 长按连翻 / 滚轮）已搬至 HostInput.cpp ------
// 搬移是纯机械操作（SIMP-34 重构），符号与行为不变；基线见 src/Tests/hostcontract_baseline.txt。

// 文档高 → 单元显示高：非双栏连续模式即文档真实高。
float unit_height_from_doc(float docH) {
    return docH;
}


// 文档系纵坐标对齐到整设备像素。滚动条带复用按「整设备行」平移基帧，而整帧重绘
// 若让 litehtml 用分数偏移逐字形取整，两路结果会差 1px：打开菜单/右键菜单触发的
// 整窗重绘看起来就像「页面整体上移一点点」，再点一下画布又贴回去。统一对齐后
// 任何一次重绘都落在同一像素网格。
float snap_doc_y(float y_doc) {
    const float k = host_device_scale();
    if (!(k > 0.0f)) return y_doc;
    return static_cast<float>(std::round(static_cast<double>(y_doc) * k) / k);
}

} // namespace ui_portable
