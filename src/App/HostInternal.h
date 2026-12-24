#pragma once
// A1：HostInternal.h 瘦身为「胶水聚合头」——类型定义已拆入 5 个子头文件，
// 本文件仅保留 #include 聚合 + 跨模块自由函数声明。
// 子头文件可独立 include（各自带 namespace ui_portable 包裹），
// 需要完整旧接口的 TU 仍可只 include 本文件。

#include "WxPortableHost.h"
#include "ReadingStateHost.h"       // SIMP-29 阅读状态根（快照/发布/书内覆盖）

#include <atomic>
#include <chrono>
#include <cstdint>

#include "../App/HostContract.h"   // B2：中性宿主契约命令面注册
#include "../Book/BookFactory.h"
#include "../Book/Book.h"
#include "../App/AppSettings.h"
#include "../Core/Theme.h"
#include "../Engine/MathLayout.h"
#include "../Engine/MathRaster.h"
#include "../Engine/FontDecode.h"   // woff/woff2 容器字体 → sfnt 解码
#include "MathElement.h"            // 原生 MathML 元素（math_render=native）
#include "../Book/MediaFallback.h"
#include "../Core/NightColor.h"   // N2：夜间文档颜色亮度反转（中性纯算法，图片通道排除）
#include "../Core/Lang.h"
#include "AccelDefs.h"
#include "../Core/FullBookSearch.h"  // A1-1：全书搜索中性引擎
#include "../Core/SelectionModel.h"  // L1-b：选区/链接导航中性模型
#include "../App/Commands.h"  // A4-9：手势解析与冲突归一化
#include "../Platform/DebugLog.h"  // A5-6：私有字体解码失败明确留痕（SR_DEBUG 门控）
#include "../Core/Breadcrumbs.h"  // 可观测性批：环形面包屑
#include "../Core/ObsLog.h"       // 可观测性批：分级日志 + 不变量守卫
#include "../Render/SdlBackend.h"
#include "../Render/LitehtmlClip.h"   // litehtml clipping* 链 → IRenderTarget 裁剪栈
#include "../Render/SvgCache.h"        // 原生内联 SVG 解析/栅格缓存
#include "../Render/LitehtmlContainerBase.h"  // 容器公共基类（SVG 钩子）
#include "StatusBarView.h"             // 状态栏 v3 自绘行（HostState.statusRow）
#include "TocListView.h"
#include "HomePanel.h"                 // 主页自绘面板（v5 版式）
#include "TabStripView.h"          // 自绘标签条（HostState.tabStrip）
#include "UiScrollBar.h"           // 自绘滚动条（细轨圆角，不抢焦点）
#include "../Render/ReadingLayout.h"   // E1：F8/F6/F18/F5 中性布局/状态模块（零 wx 依赖）
#include "BookSessionState.h"          // B-3：单本书会话状态聚合快照（零 wx 依赖）
#include "ScrollMetrics.h"             // 方案 C 阶段 2：全书章节高度索引/虚拟滚动条
#include "GenerationGate.h"  // G12：异步开书代际令牌门（std-only 中性模块）
#include "TabOrchestrator.h"  // A-2：标签编排纯状态机（std-only 快照→意图）
#include "ChapterTextCache.h"  // B4：全书搜索章节纯文本共享缓存
#include <litehtml/render_item.h>
#include <litehtml/el_text.h>
#include <stb_image.h>
#include <lunasvg.h>
#include <unordered_map>
#include <list>
#include <deque>
#include <atomic>
#include <mutex>
#include <thread>

#include <wx/splitter.h>
#include <wx/dcclient.h>
#include <wx/dcmemory.h>
#include <wx/image.h>
#include <wx/bitmap.h>
#include <wx/dnd.h>       // batch17：wxFileDropTarget（拖放打开）
#include <wx/frame.h>     // batch17：open_book 成功后沿父链更新窗口标题
#include <wx/simplebook.h>  // 自绘标签条：无原生页签的内容页容器
#include <wx/panel.h>
#include <wx/sizer.h>
#include <wx/filename.h>
// B5：Linux 宿主主体交互 UI 件
#include <wx/button.h>
#include <wx/checkbox.h>
#include <wx/choice.h>
#include <wx/clipbrd.h>
#include <wx/dataobj.h>
#include <wx/dialog.h>
#include <wx/filepicker.h>
#include <wx/filedlg.h>
#include <wx/font.h>
#include <wx/fontenum.h>
#include <wx/listbox.h>
#include <wx/msgdlg.h>
#include <wx/popupwin.h>
#include <wx/settings.h>
#include <wx/slider.h>
#include <wx/spinctrl.h>
#include <wx/statbmp.h>
#include <wx/statbox.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>
#include <wx/timer.h>
#include <wx/menu.h>
#include <wx/scrolbar.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <functional>
#include <set>
#include <string>
#include <vector>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <ctime>
#include <chrono>
#include <fstream>
#include <iterator>
#include <sstream>
#include <unordered_set>
#include <cctype>

#include "../Book/ReadingRecorder.h"
#include "../Platform/Platform.h"
#include "../Book/StatsCsv.h"      // P5：阅读统计 CSV 导出（中性拼装模块）
#include "../Book/StatsModel.h"    // 统计中性数据面（Books.db/Time.db 只读聚合，双平台同源）
#include "../Core/Tools.h"          // seconds2string / to_lower（纯算法，Linux 可编）
#include "../App/HomepageTemplate.h"  // 首页模板占位符注入 + 内置兜底（纯标准库）
#include <filesystem>

extern AppSettings g_cfg;
extern std::unique_ptr<ReadingRecorder> g_recorder;

namespace ui_portable {
using lang::tr;

// ---- forward declarations（部分类型不在子头文件中，仍需前向声明） ----
class JobToken;      // C2：统一任务队列令牌
struct BookStat;
struct StatsDayBucket;
struct StatsData;
struct FindHit;

} // namespace ui_portable（临时关闭——子头文件各自带 namespace 包裹）

// ---- A1 子头文件（类型定义从原 2280 行聚合头拆出） ----
#include "HostTypes.h"                          // ChapterTextIndex / ContStreamDoc / UnitRasterState / TabState
#include "../Render/VerticalMapping.h"           // vertical::Hit（竖排命中，几何只读 verticalLayout）
#include "ReadingView.h"          // SIMP-22：视图接缝（flow / paged / fxl 唯一分派点）
#include "PrelayoutTypes.h"      // PlContext / PrepConfig / PrelaidDoc / PlPool + prelayout 函数声明
#include "PortableContainer.h"   // PortableContainer 类（litehtml 容器实现）
#include "HostWidgets.h"         // BookDropTarget / BookChapterSource / FbsSession / FindHitList / PaletteList
#include "HostState.h"           // BandSlotState / HostState / g_host extern / host_init_active()

// ---- 重新打开命名空间：跨模块自由函数声明 ----
namespace ui_portable {
using lang::tr;

// ---- internal free-function declarations (shared across modules) ----
bool night_remap_on();
std::string css_escape(const std::string& s);
wxString tr_label(const char* key);
wxColor rgba8(const ColorRGBA8& c);
std::string settings_dir();
bool looks_like_font(const std::string& href);
void cleanup_legacy_font_cache();
std::string html_to_plain(const std::string& html);
std::string hex8(const ColorRGBA8& c);
std::string hex4f(const Color4F& c);
std::string escape_html(const std::string& s);
std::string url_encode(const std::string& s);
int hex_nibble(char c);
std::string url_decode(const std::string& s);
wxColor blend_rgba(const ColorRGBA8& a, const ColorRGBA8& b, int pct);
bool localtime_port(time_t t, struct tm& out);
int64_t stats_now_us();
int64_t stats_day_num(int64_t us);
std::string stats_fmt_duration(int64_t sec);
std::string stats_fmt_short(double sec);
std::string stats_fmt_relative(int64_t us, int64_t todayNum);
// 微秒时间戳 → 本地 "YYYY-MM-DD"（0 或无效返回空串）。统计页「首次打开」用。
std::string stats_fmt_date(int64_t us);
std::string default_data_dir();
std::string resolve_data_dir(bool* fellBack = nullptr);
void ensure_legacy_data_migrated(const std::string& legacyDir);
std::string stats_data_dir();
void copy_record_files(const std::string& from8, const std::string& to8);
void migrate_legacy_settings_db(const std::string& dir8);
void stats_load(StatsData& d);
std::string load_homepage_template();
std::string home_meta_line(const BookStat& b, const StatsData& sd, bool withAuthor);
std::string compose_homepage_html();
std::string compose_error_html(int errorKind, const std::string& msg);   // B6：按类别分派文案
// 结构化版：错误码/失败阶段/涉及文件/技术细节进错误页；无结构化字段时内部退回上面那个重载。
std::string compose_error_html(const notify::LoadFailureInfo& failure);
std::string compose_empty_chapter_html();   // P2-a：本章无内容显式提示（旧 HTML 模板，仅测试钩子对照用）
// 自绘提示页（错误页=1 / 空章页=2，见 NoticePage.h）：设置整页状态并量版式。
void show_notice_page(int kind, const notify::LoadFailureInfo& failure);
// HtmlWindow 展示页（方案 C）：面板内复用 HtmlPanelWx，sr:// 链接在面板内处理。
void show_about_page();       // 关于页（菜单 IDM_PORT_ABOUT）
void show_book_info_page();   // 书籍特性页（菜单 IDM_PORT_BOOKINFO；无书时显示空态）
void show_shortcut_help_dialog();  // 快捷键帮助展示页（HTML；菜单/偏好页入口）
void show_custom_theme_dialog();   // 自定义主题编辑页（HTML；色板取色走原生对话框）
void show_font_dialog();           // 字体选择页（HTML 列表/预览 + 原生搜索框）
bool dump_font_page_png(const std::string& path_utf8, const std::string& query);  // 冒烟取证
bool dump_shortcut_help_png(const std::string& path_utf8);  // 冒烟取证：导出帮助页 PNG
bool dump_custom_theme_png(const std::string& path_utf8);   // 冒烟取证：导出自定义主题页 PNG
// 冒烟取证：导出统计页 PNG。current_book 非空时按「本书」作用域显示该书的范围内时长；
// win_w/win_h <= 0 时沿用 1000x740。
bool dump_stats_page_png(const std::string& path_utf8, int scroll_y, int page = 0,
                         int book_index = -1, int sort_col = -1, int sort_desc = -1,
                         const std::string& current_book = {}, int win_w = 0, int win_h = 0,
                         int cursor_row = -1);
bool dump_settings_page_png(const std::string& path_utf8, int scroll_y, int page = 0,
                            const std::string& drop_id = {});  // 冒烟取证：导出设置页 PNG（可展开下拉）
bool dump_about_page_png(const std::string& path_utf8, int w, int h);  // 冒烟取证：关于页对话框 PNG
bool dump_book_info_page_png(const std::string& path_utf8, int w, int h);  // 冒烟取证：书籍特性页 PNG
std::string palette_shortcut_for(const palette::Entry& e);
double stats_nice_max(double maxSec);
void ensure_bg_image();
void set_status_text(const std::string& utf8);
// 错误档（停留 3500 ms；普通消息 2200 ms）。错误只走「错误页 + 提示带 + 告警槽」，
// 永不进状态栏常驻字段（spec §19.7 / SIMP-75 单写者）。
void set_status_error(const std::string& utf8);
// 状态栏「字段」显隐菜单的唯一入口（右键与菜单栏「视图 → 状态栏字段…」共用）。
void show_status_fields_menu();

// 画布底部提示带（2026-12-22 用户拍板 C）：瞬时消息不再写状态栏，改成贴在画布
// 底部内侧的提示带，到期直接消失（不做淡入淡出），不创建任何窗口——所以不吃事件。
// 停留：普通 2200 ms / 错误 3500 ms；连发直接替换，不排队。
void show_toast(const std::string& utf8, bool error = false);
int toast_remaining_ms();     // 取证：距过期还剩多少毫秒（未显示时 0）
bool toast_is_error();        // 取证：当前提示带是不是错误档
bool toast_active();
const std::string& toast_text();
void toast_tick();            // 每秒一次的过期检查（由 canvas 定时器驱动）
int toast_band_x();
int toast_band_y();
int toast_band_w();
int toast_band_h();
void toast_band_clear();
void toast_dismiss();         // 立即收起（切书/退出时用）
void snapshot_save_active();
// SIMP-81：阅读会话快照——recorder 绑定（books.id）与 active 标签的**同一份**视图。
// 切标签/开书/关标签时由宿主换绑；on_record_tick 只信这份快照，不再分别读
// g_host.active 与 m_book_record.id（那正是「B 书章名写进 A 书 id」的来源）。
struct ReadingSession {
    std::int64_t bookId = -1;       // 绑定的 books.id；-1 = 未绑定
    const TabState* tab = nullptr;  // 绑定时确认过的 active 标签
    std::uint64_t epoch = 0;        // 换绑序号（诊断/取证用）
};
ReadingSession reading_session_snapshot();
void reading_session_rebind();      // 切标签换绑：重载目标书记录并以当前 active 重绑
void reading_session_bind_loaded(); // 开书已装载记录后只绑会话（不再重读记录）
void reading_session_clear();       // 解绑（在销毁正在记录的标签之前调用）
bool foreground_active();
void update_anchor_record();
// 把当前 live 位置写进记录并同步落盘：关窗/失焦/切书时调用。
// 1 Hz 的 on_record_tick 会落后于真实滚动位置（实测 10.6 px），拿它的快照
// 当验收判据等于自证正确。
void record_flush_now();
void apply_pending_anchor();
// 函数模板：定义必须在头文件，供各模块 TU 实例化（原单 TU 内联于 host_state 段）。
template <class F>
void run_timer_guarded(const char* timer_name, F&& fn)
{
    try {
        fn();
    } catch (const std::exception& e) {
        try {
            std::ofstream f(settings_dir() + "timer_exception.log", std::ios::app);
            if (f) f << "timer=" << timer_name << " std::exception: " << e.what() << "\n";
        } catch (...) {}
        throw;
    } catch (...) {
        try {
            std::ofstream f(settings_dir() + "timer_exception.log", std::ios::app);
            if (f) f << "timer=" << timer_name << " non-std exception\n";
        } catch (...) {}
        throw;
    }
}
void on_record_tick();
void on_flush_tick();
sel::Point doc_point_from_client(const wxMouseEvent& e);
// F6 流式双栏连续：线性映射无法表达两列错位切片，这两个入口按行/列换算；
// 其他模式与 client_to_doc/doc_to_client 等价。
sel::Point doc_point_at_client(float cx, float cy);
// 竖排命中：客户区 → (列, 字形, 源字节偏移)。几何来自绘制时缓存的 layout
//（vertical::hit_test，与绘制同一份字形表）。非竖排模式或几何未就绪返回 false。
bool vertical_hit_client(float cx, float cy, vertical::Hit& out);
// 竖排选区起点/扩展：以命中字形的源字节偏移写入 textSel（与复制/查找同一坐标）。
void vertical_selection_drag(float cx, float cy, bool begin_new);
sel::Point doc_point_to_client(float dx, float dy);
void clear_selection();
void esc_clear_selection();
// SIMP-34：wx 键码 → 中性码（键位表的边界翻译；测试钩子与键位处理器同源）。
int keymap_neutral_key(int wxKey);
std::string basename_of(const std::string& p);
bool scroll_to_fragment(const std::string& fragment);
bool fragment_y(const std::string& fragment, float& y_out);              // S5：片段锚点 → 章内 y
float reading_line_h_doc();   // 正文行高（文档 px = font_size × max(1, line_height)）
int wheel_notch_step_px();     // 滚轮单格步长（DIP，round(3×行高) 下限 40）
bool text_offset_y(std::uint32_t offset, float& y_out, float* line_h_out = nullptr);  // S5：偏移 → 章内 y
void navigate_link(const std::string& href);
// SIMP-9：正文链接返回栈。push 把当前阅读点压栈（与位置记录同一份锚口径）；
// back 弹栈并恢复——同章走像素量（逐像素相同），跨章走锚点三级降级。空栈返回 false。
void nav_history_push_current();
bool nav_history_back();
// 当前阅读点锚：章内比例 + 章内字符偏移 + 上下文片段/指纹。
// 位置落库（update_anchor_record）与返回栈共用同一份，避免两套口径漂移。
struct ReadingAnchor {
    float ratio = -1.0f;
    std::int64_t charOffset = -1;
    std::string snippet;
    std::string fingerprint;
};
ReadingAnchor capture_reading_anchor();
bool visible_top_text_offset(std::uint32_t& out);   // SIMP-97：视口首字符偏移
void capture_reflow_anchor();          // SIMP-97：改排版前抓视口首字符
void apply_reflow_anchor_if_pending(); // SIMP-97：新文档落地后回到该字符
void apply_cursor(const std::string& cursor);
// P1/P2：选区高亮层。selection_hit_rects() 返回本帧缓存的命中矩形（文档坐标；
// spread 槽位路径为客户区坐标），供 DC 快速路径叠加与取证钩子使用。
const std::vector<sel::Rect>& selection_hit_rects();
// 选区填充的有效色（亮底压深 / 暗底提亮，按 1.2 的明度对比定档；只叠靠近页面底色的
// 像素，字墨保持正文色）。绘制与取证钩子共用这一份，别各写一套。
ColorRGBA8 selection_fill_color();
// P1：把基帧（无高亮）按当前选区缓存矩形叠加高亮到 wxImage（物理像素，alpha 混合）。
void blend_selection_highlight(wxImage& frame, float dsf);
// 只混合落在 clipPhys（物理像素，画布客户区坐标）内的部分；nullptr = 全帧（语义同上一行）。
void blend_selection_highlight_clip(wxImage& frame, float dsf, const wxRect* clipPhys);
// v7：搜索命中的正文高亮。走与选区同一条混合通道，只换颜色与区间来源：
// find_hit_highlight_active() 判断当前是否有可画的命中（同章、文本索引就绪），
// blend_find_hit_highlight() 把 accent_soft 叠到基帧上（不改排版、只改像素）。
bool find_hit_highlight_active();
void blend_find_hit_highlight(wxImage& frame, float dsf);
// litehtml 自带 word 级选区（document::allow_selection）。阅读器的选区是自研的字符级模型，
// 每个文档建档后一律关掉：① 不让两套状态机同时跑（上游每次按下都会 walk 词表建一份选区）；
// ② 若书的 CSS 里出现 ::selection，上游会把高亮画进正文栅格，与本应用的叠加式高亮叠成两层。
inline void disable_litehtml_selection(const litehtml::document::ptr& doc)
{
    // SR_SEL_NATIVE_ON=1 是取证开关（反向臂）：保留上游 word 选区，用来复现
    // 「::selection{#b4d5ff} 按词画进正文栅格 / 与本应用叠加高亮抢同一份状态」。
    // 生产路径一律不置位；判定见 SIMP-37 报告。
    static const bool keepNative = [] {
        const char* v = std::getenv("SR_SEL_NATIVE_ON");
        return v && *v && std::string(v) != "0";
    }();
    if (!doc || keepNative) return;
    doc->allow_selection(false);
}

// ---- 字符级文本选择（扁平章节索引，见 ChapterTextIndex）----
// 惰性构建；document 对象变化（换章 / 改宽度）即重建，zoom 不触发。
void ensure_text_index();
// 文档坐标 → 扁平文本字节偏移；未命中任何文本项返回 false。
bool text_hit_at(float doc_x, float doc_y, std::uint32_t& byte_out);
// 文档坐标 → 所在文本项的 [begin,end)（双击选词）；未命中返回 false。
bool text_item_range_at(float doc_x, float doc_y, std::uint32_t& b, std::uint32_t& e);
// 两端点各自命中后写入 TextRange（拖动 / 钩子共用）；两端都未命中则清空。
void selection_set_from_points(float ax, float ay, float fx, float fy);
// 当前是否走字符级文本路径（索引有内容且 textSel 有效）。
bool text_selection_active();
// P1：基帧失效（滚动/翻页/缩放/主题/文档变化/模式切换等钩子调用）。
void invalidate_base_frame();
// P3：hover 命中缓存清理（文档/滚动变化）。
void invalidate_hover_cache();
// C5/C6：spread / RTL 选区槽位——屏幕→槽文档坐标反算（dx/dy 平移 + scale 缩放）。
struct SpreadSelSeg {
    litehtml::document* doc = nullptr;   // 由 g_host 持有（g_host.active->doc / fxlDocOther）
    float dx = 0.0f, dy = 0.0f, scale = 1.0f;
    int   spine = -1;
};
// 当前激活的 spread 模式（流式双栏 / FXL 双文档）返回各槽段；否则 false。
bool spread_selection_segs(std::vector<SpreadSelSeg>& out);
// C3：按元素找其渲染项并取 absolute_ri_box（双击选词与高亮/复制同口径）。
litehtml::position absolute_box_for_element(const litehtml::element::ptr& el);
// 当前视图换算（C1/C2 共用，含 offset_y_doc）。
sel::ViewMapping current_view_mapping();
bool is_block_tag(const char* tag);
litehtml::position absolute_ri_box(const std::shared_ptr<litehtml::render_item>& ri);
std::string extract_selection_text();
void copy_selection_impl();
bool pg_is_paged();
int pg_viewport_h();
float pg_viewport_h_doc();
int pg_page_count();
int pg_current_page();
void pg_goto_page(int n);
int reading_text_layout_w(int w);      // 文本书版心宽（连续/分页、UI/worker 共用）
// 版心水平位置（文档 px）：放得下居中；固定宽度放不下时从 0 点渲染并允许 pan_x_doc
// 在 [-(layout_w - avail_w), 0] 内横向平移。
float reading_offset_x_doc(int layout_w, float avail_w);
void apply_paged_layout_snap();        // 分页排版出口：单页 fit + 页边界对齐
// SIMP-22 视图接缝：单页 contain 适配（PagedView::fit_viewport 与排版出口共用）。
void apply_single_page_fit();
// FXL 单页翻页形态（一 spine 一项 = 一整页，未开连续、无双页/竖排修饰）。
bool fxl_page_active();
// 视口几何刷新（缩放/resize 后：fit → 居中偏移 → 滚动范围 → 重绘）。
void update_viewport_geometry();
// 卸载锚点文档并清掉以它为键的缓存（换章/远跳前的统一出口）。
void release_active_document();
// ---- E1 阅读体验功能批（F8 自动滚屏 / F6 双页 / F18 竖排 / F5 FXL） ----
void reading_features_sync();        // 懒加载视图偏好 + 同步 F8 定时器与模式态
void reading_prefs_reload();
std::string current_book_prefs_key();  // P1a/B-1：当前活跃书的偏好分节键（书身份），无书返回空
std::string current_book_prefs_legacy_key();  // B-1：旧版原始路径键（仅升级回落读取）
// B-3：TabState → BookSessionState 聚合（纯字段搬运，不动资源）。
BookSessionState book_session_capture(const TabState& ts);
void reading_set_layout_mode(int mode);   // A1：页布局四模式 0=单页 1=双页 2=书籍视图 3=漫画
void reading_set_continuous(bool on);     // B：连续/分页正交轴（setting.toml [reading_view] continuous）
void reading_toggle_two_page();
void reading_toggle_vertical();
void reading_toggle_fxl_dual();
void autoscroll_sync();
void autoscroll_on_timer();
void autoscroll_note_interaction();
bool reading_comic_spread_active();  // F6：CBZ/CBR/PDF 图像序列双页
bool reading_flow_spread_active();   // F6：EPUB/TXT 流式书双栏（半宽排版+双切片）
bool reading_flow_continuous_active();  // 方案 A：流式书连续恒单栏（双页布局无效，菜单置灰用）
bool reading_vertical_active();      // F18：流式书竖排
bool reading_fxl_spread_active();    // F5②：FXL 相邻两 spine 完整双文档并排
void spread_nav(int delta);          // F6：双页 spread 翻页
void fxl_spread_nav(int delta);      // F5②：FXL 双 spine spread 翻页（重建主文档）
bool paint_fxl_spread(int w, int h); // F5②：两 spine 文档绘制到 F6 一致槽位
void vertical_scroll_by(float dx);   // F18：竖排列轴滚动（dx 正 = 向前 / 往左）
void vertical_page_turn(int delta);  // F18：竖排整页翻动（章内一页版心宽，章末衔接相邻 spine）
float vertical_pitch();              // F18：竖排列距（= 字号 + 列间距，与 layout_vertical 同口径）
int vertical_page_columns(float page_w);  // F18：一页放得下的整列数（页宽必须是列距整数倍）
int vertical_page_count();           // F18：竖排总页数（列数 ÷ 页列数，向上取整）
float vertical_offset_x();           // F18：列轴合成偏移（页原点 + 连续平移），绘制/命中共用
void vertical_pan_by(float phys_px);  // F18：列轴连续平移（物理 px，正 = 内容右移/看前一列）
int vertical_page_index();           // F18：竖排当前页索引（0 基，页原点按页宽步进）
float vertical_page_width();         // F18：竖排版心宽（一个「页」的可见列宽，列布局与翻页步长共用）
float vertical_max_scroll(float content_w, float page_w);  // F18：列轴可滚上限（绘制与滚动共用）
void wheel_step(int step_px);        // 滚轮步进单一出口（物理 px，正=向下）：真机滚轮与测试钩子同口径
void pan_x_by(float phys_px);        // 横向平移版心（物理 px，正=右移）：中间键拖动/Shift+滚轮/钩子共用
bool paint_comic_spread(int w, int h);
bool paint_flow_spread(int w, int h);
bool paint_vertical_reading(int w, int h);
void advance_spine_forward();        // F8 边界安全衔接下一章
void render_current_chapter();
void on_paint(wxPaintEvent&);
// 滚动取证环（SR_TRACE_RING=1，纯旁路）：type 0=动画帧 1=整帧绘制 2=条带绘制 3=注入点击。
void scroll_trace_record(int type, float scroll, int a1 = 0, int a2 = 0);
// 落点取证（SR_ARRIVE_DBG=1，只读）：末段每帧的落点/吸附/carry/帧后位置。
void arrive_dbg_log(double nowMs, double p1, double cur, double wantRaw, int step,
                    double carry, int cap, bool ended, double yAfter, int rest, bool arriving);
void scroll_trace_dump(const std::string& dir);
void register_portable_contract();
std::string tip_normalize_ws(const std::string& in);
void hide_tooltip();
// 取证：浮层真正从隐藏变显示的累计次数（已显示时的重复 Show 不计）。
int tooltip_show_count();
void tooltip_show_count_reset();
void show_tooltip_now();
void schedule_tooltip(const std::string& text, const wxPoint& pos, int delayMs = -1);
// 锚点就地预览的缓存计数器（进状态 dump，用来证明 DOM 查询被压掉了）。
int hover_text_cache_hit();
int hover_text_cache_miss();
int hover_text_select_one_calls();
void hover_anchor_el(const litehtml::element::ptr& el, const wxPoint& pos);
void hover_image_el(const litehtml::element::ptr& el, const wxPoint& pos);
void hover_leave();
litehtml::element::ptr ri_find_target(const std::shared_ptr<litehtml::render_item>& ri, int x, int y);
std::uint64_t ri_find_target_call_count();   // P2-4：全树命中遍历计数（诊断）
litehtml::element::ptr descendant_anchor(litehtml::element::ptr el);
litehtml::element::ptr ancestor_anchor(litehtml::element::ptr el);  // P2-4：over_element 父链上溯
void run_find_impl();
void refresh_find_state();
void jump_to_hit_impl();
void find_next_impl(bool forward);
void refresh_fullbook_progress();
void finish_fullbook_impl(std::shared_ptr<FbsSession> session);
void cancel_fullbook_impl();
void start_fullbook_impl();
void jump_fullbook_hit_impl(int sel);
bool focus_inside_find();
void position_find_float();
void close_find_bar_impl();
bool focus_inside_palette();
void position_palette_float();
void refresh_palette_rows();
void close_palette_impl();
void activate_palette_row(int idx);
std::string window_book_title(Book* b, const std::string& path);
// D6：窗口标题唯一文本口径与唯一写入出口（控制字符剔除 + 空白折叠 + 码点截断至
// 64 并以 U+2026 收尾）。开书入口与状态更新同用一份，SetTitle 入参有界。
std::string window_title_text(const std::string& book, const std::string& chapter);
void apply_window_title(const std::string& book, const std::string& chapter);
bool statusbar_any_field_visible();
void apply_status_theme();
void apply_panel_theme();   // 目录树/画布容器底色随主题刷新
// 夜间图片调暗：按当前主题与档位把合成增益推给渲染层（启动期与主题提交时都要调）。
void apply_image_dim();
int image_dim_gain();
void apply_toc_visibility();
// 目录三态（SIMP-42）：收起 / <680 DIP 整宽覆盖正文 / ≥680 并排。幂等。
void apply_toc_layout(bool show);
// 覆盖态下目录尺寸跟随内容区（非覆盖态无操作）。幂等，可由布局入口每帧调用。
void toc_sync_overlay_geometry();
void update_status_context();
// 帧率采样监控启停（壳层 framerate_timer 钩子 / 启动按配置恢复）。
void set_frame_rate_monitoring(bool enabled);
void sync_vscroll();
wxFrame* parent_frame();
void write_test_snapshot();
// C1：test_hooks 模块所需内部助手（原 HostContract.cpp 文件级 static）。
std::string fs_parent_u8(const std::string& p);
float viewport_w_doc();
float viewport_h_doc();
bool continuous_active();
bool single_page_geometry_active();
// S-3：滚动模式单点判定（唯一真源）+ 单一上限出口。
// 旧实现三条并列门控（single_page_geometry / continuous_handoff / fxl_continuous）
// 散落各处各写一遍，每加一类书都要补 || 分支；现收敛为一个枚举结果。
using ScrollMode = reading::cont::ScrollMode;
ScrollMode resolve_scroll_mode();
// 单一滚动上限出口（文档 px）：所有滚动钳制共用同一口径。
float scroll_limit_doc();
// FXL 固定版式书的连续滚动（跨页纵向平铺）：与页族书同一章带模型。
bool fxl_continuous_active();
float cont_next_height();
float cont_prev_height();
litehtml::document* ensure_cont_prev_doc(int spine, float& out_height);
litehtml::document* ensure_cont_next_doc(int spine, float& out_height);
litehtml::document* stream_unit_doc(int spine, float& out_height);
bool unit_cache_try_present(wxDC& dc, int w, int h, int w_phys, int h_phys, float dsf);
void unit_raster_invalidate();
// P3 跨页连续（SpreadStack）：单元 = 行。
bool spread_units_active();
int spread_unit_count();
int spread_unit_of_spine(int spine);
int spread_unit_first_spine(int unit);
int stream_anchor_unit();
void spread_scroll_stream(float dy);
bool paint_spread_stream(int w, int h);

// P1b 连续流式（ChapterStream）窗口：全局坐标 + 高度索引 + 交集驱动绘制。
bool stream_scroll_active();                       // 模式 == ChapterStream
float unit_height_from_doc(float docH);            // 文档高 → 单元显示高
double stream_global_y();   // 锚点派生的全局坐标；**可能 > max_global，消费方须自己钳**
litehtml::document* stream_ensure_doc(int spine, float& out_height);
void stream_install_doc(int spine, litehtml::document::ptr doc,
                        std::shared_ptr<PortableContainer> container, float height);
void stream_request_window();                      // 按视口跨章数向 worker 申请预排版
void stream_apply_pending();                       // 邻章到位后继续挂起的全局目标
bool paint_flow_slices(int w, int h);              // 连续流统一切片绘制（flow::plan）
// 文档系纵坐标对齐整设备像素（整帧重绘与条带复用共用同一像素网格）。
float snap_doc_y(float y_doc);
float host_device_scale();                          // 文档系 → 设备行换算比（zoom×dsf）
void continuous_scroll_stream(float dyDoc, bool light);       // 全局坐标推进（ChapterStream）
bool stream_pool_holds(const void* doc);          // 窗口池是否持有该文档（保活判据）
int stream_window_radius();                      // 窗口半径（按视口跨章数自适应）
float stream_anchor_max_y();                       // 锚点 scroll_y 合法上限（章高）
void ensure_doc_target(litehtml::document* doc);
// 当前文档实际使用的容器：worker 预排版文档自带容器，可能不是 g_host.active->container。
// 图片列表/悬停缩略/整图解码必须查该容器，否则图片缓存查空。
PortableContainer* active_doc_container();
float continuous_max_y();
bool continuous_handoff_eligible();
bool paged_text_prefetch_active();   // 阶段12：分页文本书邻居 worker 预排版
bool cont_band_active();
bool book_metrics_active();
void jump_to_global(double g);
void jump_to_ratio(double ratio);
// S5 导航单一出口：所有入口（目录/搜索/百分比/滚动条/进度读数）只经这三个函数。
// nav_go_anchor：目标锚点（章 + 章内文档 px）→ 全局坐标 → jump_to_global。
void nav_go_anchor(int spine, double local_doc);
// nav_global_now：当前位置的全局坐标（prefix(锚点章) + scroll_y，按 flow 钳制）。
double nav_global_now();
// nav_ratio_now：当前位置的全书进度 [0,1]（滚动条滑块/状态栏百分比/进度线共用）。
float nav_ratio_now();
// C1：test_hooks 只读状态访问器（类型留在 HostContract.cpp）。
size_t prep_chapter_count();
std::string prepare_chapter_cached(Book* book, int spine);  // 文本书相邻章预处理缓存（HostContract_Reading.cpp 跨 TU 调用）
int ui_layout_count();
int worker_layout_count();

// SIMP-22 渲染浪费审计：一次动作的绘制/排版计数快照（只读，默认零行为影响）。
// 「整帧重绘」与三类缓存命中分开计，否则「paint 次数」看不出一次滚动到底重画了几屏。
struct WasteCounts {
    long long paint_frames = 0;   // on_paint 进入次数
    long long paint_home = 0;     // 主页自绘（无离屏目标）
    long long paint_drag = 0;     // 选区拖拽快速路径（基帧 memcpy + 高亮）
    long long paint_unit = 0;     // 单元条带缓存命中（页族/FXL 连续）
    long long paint_band = 0;     // 滚动高带缓存命中
    long long paint_strip = 0;    // 连续流条带复用命中（只画新露出的一带）
    long long paint_full = 0;     // 整帧重绘（begin + clear + doc->draw 整视口）
    long long paint_repeat = 0;   // 滚动中「重复上一帧」兜底（推迟整场景重画）
    long long layout_ui = 0;      // UI 线程排版次数
    long long layout_worker = 0;  // worker 排版次数
    long long present_convert = 0;  // RGBA→RGB 整帧转换次数
};
WasteCounts peek_waste_counts();
void reset_waste_counts();
bool pl_current_pending();
// 目录模型重建耗时（含 nav 点摊平 + 树构建 + 编号；不含可见行物化）。
// 钩子取证用：判据要求「换成分段/全量加载后，打开目录不差于改前」。
double toc_model_build_ms();

// 目录模型重建的分段耗时（flatten/parents/build/finalize/expand）。
std::string toc_build_phases();

bool pl_jump_pending();
int pl_jump_attempts();
// 跳转校正统计：calls=进入判定次数，hidden=旧容差会放过、新容差会校正的次数
// （判定差，不是「残差<8px」的次数），ran=真正二次定位次数，maxResid=最大残差(doc px)，
// newSkip=新旧都跳过的次数。恒等式：oldSkip = newSkip + hidden。
void pl_jump_refine_stats(int& calls, int& hidden, int& ran, double& maxResid,
                          int& newSkip);
void zoom_perf_stats(int& calls, long long& totalUs, long long& maxUs);
int current_page_number();
bool status_page_span(int& first, int& last, int& total);
std::string status_text_encoding(const BookFormatInfo& fi);
// 开书四段计时：排版段闭合（首个 doc 就绪）与首帧段闭合（这一帧真正画完）。
void open_trace_layout_done();
// 首帧优先：提交开书 → 内容就绪 → 首帧画完。与 SR_TRACE 无关，供非关键工作让路。
//   背景：开书窗口内 update_status_context() 实测 124-143 ms 排在首帧之前，
//   用户看到正文被推迟；状态栏/阅读特性同步因此让到首帧之后。
void open_first_frame_begin();
void open_first_frame_content_ready();
bool open_first_frame_painted();      // 本次 paint 就是首帧 → 返回 true（并清除门控）
bool open_first_frame_pending();      // 仍在等首帧
double open_wait_elapsed_ms();          // SIMP-97：等待期已过毫秒（加载环门控）
void open_trace_paint_done();
// SR_TRACE=open 是否开启（供排版 worker 等其它 TU 决定是否打细分点）。
bool open_trace_on();
// C4：SR_TRACE=open 门控的通用 trace 行（互斥保护，可自 worker 线程调用）。
// Prelayout worker 建档（每线程各留一份已解析样式表；跳过条件同 create_document_cached）。
litehtml::document::ptr create_document_worker(const char* html,
                                              litehtml::document_container* container,
                                              const std::string& user_css);
void open_trace_line(const std::string& line);
// R3-2：按书重建目录树（open_book 与切标签快路径共用；tocOverride 为冷缓存目录）。
void toc_rebuild_tree(const std::shared_ptr<Book>& book, const std::string& path,
                      const std::vector<OCFNavPoint>* tocOverride);
// C1：tabs_controller（HostContract 注册为契约槽位）。
std::string book_identity_key(const std::string& path);
int tab_index_of(const TabState* ts);
// A-2：用 TabState 只读快照构造编排视图（不复制书/文档数据）。
uitabs::View make_tab_view();
// C：登记某标签为本轮最近激活（defaultTab 不参与保活池，自动忽略）。
void tab_mark_activated(TabState* ts);
// C：保活标签数超限时驱逐最久未激活的后台标签（释放全量资源，保留位置/偏好快照）。
void tabs_evict_lru_if_needed();
void tabs_rebuild_impl(const std::vector<std::string>& paths);
int tabs_add_instance_impl(const std::string& p);
bool tabs_switch_impl(int idx);
void tabs_close_impl(int idx);
// S-2：多标签页总开关运行时切换（收敛为单阅读视图 / 展开为多标签视图）。
void tabs_set_mode_impl(bool enabled);
int tabs_find_path_impl(const std::string& p);
// 标签条同步：标题/激活/显隐（多标签才显示）从 tabStates 单一真源投影。
void tabs_sync_strip();
// 目录展开状态按书记忆（[toc_state] 键集上限）。
inline constexpr size_t kTocStateMaxKeys = 512;
inline constexpr size_t kTocStateMaxBooks = 64;
std::string fs_filename_u8(const std::string& p);
uint64_t fnv1a64(const std::string& s);
bool file_stamp(const std::string& path, uint64_t& size, uint64_t& mtime);
std::string toc_state_key(const std::string& book_path);
std::string toc_node_key(const std::string& label, const std::string& href);
// 当前视口锚点对应的目录节点下标（同 spine 多小节时按锚点 Y 选择）；及其实章标题（状态栏）。
int toc_item_for_viewport();
std::string toc_chapter_label_for_viewport();
void flush_toc_state();
void metrics_save_now();
void book_metrics_reset_for_book(const Book* book,
                                 const std::vector<uint32_t>& chars);
void prelayout_clear_all();
// ---- B1：全书高度索引（HostMetrics.cpp）----
bool book_metrics_active();
void ensure_book_metrics();
void metrics_measure_current();
void metrics_save_now();
void book_metrics_reset_for_book(const Book* book, const std::vector<uint32_t>& chars);
void metrics_record_measurement(int spine, float h);
uint64_t metrics_typography_hash(int layoutW);
// ---- B1：滚动引擎（HostScroll.cpp）----
float scroll_limit_doc();
float stream_anchor_max_y();
float continuous_max_y();
void spread_scroll_stream(float dy);
void continuous_scroll_stream(float dyDoc, bool light);
void cont_promote(int delta, float new_scroll, int new_spine);
void scroll_by_impl(int dy, bool light);
void scroll_by(int dy);
void scroll_anim_stop(bool commit);
void scroll_anim_shutdown();
void smooth_scroll_wheel(int dy_px);
// 单调时钟毫秒（HostScroll 定义，HostPaint 的行栅格取证钩子共用）。
double smooth_now_ms();
// SIMP-34：滚轮加速度只作用于连续平滑滚动这一支（视图层调用前过一遍）。
int wheel_scroll_delta(int step_px);
void sync_display_frame(TabState* a);
void on_scroll_anim_tick();
void on_scroll_prefetch_tick();
void scroll_prefetch_schedule();
extern int gPrefetchDirection;
bool band_cache_eligible();
void band_virtual_bounds(float& vmin, float& vmax);
bool band_slot_meta_current(const BandSlotState& b, int w_phys, int h_phys, float dsf);
int band_find_slot(float scroll, float dsf, int w_phys, int h_phys);
bool band_render_slot(int slot, int w, int h, int w_phys, int h_phys, float dsf,
                      float base, bool prefetch);
bool paged_single_handoff(float dyDoc);

std::string stats_date_ymd(int64_t us);
stats_csv::Report build_csv_report(const StatsData& data);
// SIMP-18：新模型导出（与页面同口径）。
stats_csv::Report build_csv_report(const StatsPage& page);
void export_stats_csv(const StatsPage& page);
void export_stats_markdown(const StatsPage& page);
// SIMP-79：导出拆两段 —— UI 线程只选路径（一帧内出框），装配/写盘在工作线程。
bool export_pick_path(bool csv, std::string& path8);
void export_write_report(bool csv, const stats_csv::Report& rep, const std::string& path8);
void export_stats_csv(const StatsData& data);
void export_stats_markdown(const StatsData& data);

// SIMP-39 阶段四：HostNav.cpp（原 HostContract.cpp F 块）共享的计数器与助手。
// g_refine* 是原 HostContract.cpp 文件级 static，定义已随 jump_maybe_refine 搬进 HostNav.cpp；
// 校验统计出口 pl_jump_refine_stats() 仍在 HostContract.cpp，故在此 extern。
extern int g_refineCalls;
extern int g_refineNewSkip;
extern int g_refineHidden;
extern int g_refineRan;
extern double g_refineMaxResid;
// 文本书相邻章预排版（定义仍留在 HostContract.cpp，HostNav.cpp 的 jump_to_global_impl 也调用）。
void text_prefetch_neighbors();

// SIMP-39 阶段四 D 块：绘制/落屏层（HostPaint.cpp）与 HostContract.cpp 共用。
// flush_selection_pending 原在匿名命名空间内（倦选区与绘制都调用），定义已移到 ui_portable 作用域。
void flush_selection_pending(bool force);
// 跨页帧分段计时：SegStat 定义在 PrelayoutTypes.h，实例定义在 HostContract.cpp。
extern SegStat g_segStrip;

// SIMP-39 阶段四 D 块：绘制层计数器（定义在 HostContract.cpp，绘制与统计两边读写）。
extern std::atomic<long long> g_paintHome, g_paintDrag, g_paintUnit, g_paintBand,
                              g_paintStrip, g_paintFull, g_paintRepeat;
// 页族书邻页预取（HostContract.cpp 定义，on_paint 首次上屏后调用）。
void maybe_start_paged_prefetch();

} // namespace ui_portable
