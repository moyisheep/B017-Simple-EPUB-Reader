// ============================================================
// reading_layout.h —— 阅读体验功能批 E1 中性布局/状态模块
//
// 覆盖功能（docs/audit-parts/03-build-structure-features.md §3.2）：
//   F8 自动滚屏：AutoScrollController 纯状态机（恒速步进/暂停恢复/交互暂停/边界）
//   F6 双页模式：compute_spread 漫画/PDF 双页并排几何（封面单页偏移 + RTL 顺序）
//   F18 竖排排版：layout_vertical 中文 vertical-rl 列布局（列从右向左、标点行距）
//   F5 EPUB FXL：compute_fxl_fit 固定版式原始尺寸缩放（单页/双页联动）
//   视图偏好：ReadingViewPrefs 独立 ini 持久化（app_settings 属 app/ 域，本批不改）
//
// 设计约束：
//   - 零 wx 依赖、零 litehtml 依赖；F18 的实际像素绘制由宿主/测试经
//     render::IRenderTarget 完成（本模块只产出确定性几何）。
//   - 全部为纯函数/小状态机，可直接被 tests_host 链接做布局级/状态机断言；
//     app_wx 经 app_wx.cmake 源集锚点编入。
// ============================================================
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace reading {

// ------------------------------------------------------------
// F8 自动滚屏控制器（与 UI 定时器解耦的纯逻辑）
//
// 速度单位 px/秒（与 AppSettings.autoscroll_px 同口径：0=关，>0=恒速）。
// 宿主 wxTimer 以 ~16ms 周期调用 tick()，把返回的 dy 应用到滚动偏移；
// hit_bottom 时宿主负责翻章/翻页并把 scroll_y 复位。
// ------------------------------------------------------------
class AutoScrollController {
public:
    // 速度钳制在 [0, 4000] px/s，避免异常配置导致飞滚。
    void set_speed_px_per_sec(float v);
    float speed_px_per_sec() const { return speed_; }

    void set_enabled(bool on);
    bool enabled() const { return enabled_; }

    // 手动暂停/恢复（用户显式暂停；与交互临时暂停相互独立）。
    void pause();
    void resume();
    bool manual_paused() const { return manualPaused_; }

    // 用户手动交互（滚轮/按键/拖拽/滚动条）：进入临时暂停，
    // 距最后一次交互超过 resume_after_ms 后自动恢复（焦点/交互自动暂停）。
    void note_interaction(int64_t now_ms);
    void set_interaction_resume_ms(int ms);
    int interaction_resume_ms() const { return resumeAfterMs_; }

    void reset();

    struct TickResult {
        float dy = 0.0f;          // 本帧建议向下滚动像素（>=0，已做亚像素累积取整）
        bool hit_bottom = false;  // 应用 dy 后到达内容底部（宿主应安全衔接下一章/页）
        bool paused = false;      // 本帧处于暂停（手动或交互），dy 恒为 0
    };
    // dt_sec：距上次 tick 的秒数；now_ms：单调时钟毫秒；
    // viewport_h/content_h/scroll_y：当前滚动几何（DIP）。
    TickResult tick(double dt_sec, int64_t now_ms,
                    float viewport_h, float content_h, float scroll_y);

private:
    float speed_ = 200.0f;
    bool enabled_ = false;
    bool manualPaused_ = false;
    int64_t lastInteractMs_ = -1;
    int resumeAfterMs_ = 2500;
    float accumPx_ = 0.0f;   // 亚像素累积，保证低速时不丢步
};

// ------------------------------------------------------------
// F6 双页 spread 几何（漫画 CBZ/CBR、PDF 优先；EPUB 流式双栏复用槽位语义）
//
// 页码均为 0 基 spine/页索引。封面偏移 cover_offset=true 时第 0 页单独占
// 第一个 spread，其后按 (1,2),(3,4)... 配对；false 时直接 (0,1),(2,3)...。
// RTL（日式漫画）：同一对中较小页码放在右侧（先读位），较大页码在左侧；
// LTR：较小页码在左侧。封面单页始终放在"先读位"槽（LTR 左 / RTL 右）。
// ------------------------------------------------------------
struct SpreadSlot {
    int page = -1;        // 0 基页索引；-1 = 空白槽（末页奇数时的对侧）
    float x = 0.0f;       // 视口坐标（DIP，左上）
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
    bool cover = false;    // 封面单页槽
    bool primary = false; // 先读位槽（LTR 左 / RTL 右）
};

struct SpreadLayout {
    std::vector<SpreadSlot> slots;  // 1（封面/末页单页）或 2
    int spread_index = 0;
    int spread_count = 1;
    bool cover_single = false;
};

// 总 spread 数（page_count<=0 时返回 1 兜底）。
int spread_count(int page_count, bool cover_offset);
// 指定 spread 的第一页（0 基）；空 spread 返回 -1。
int first_page_of_spread(int spread_index, bool cover_offset);
// 某页所属 spread 索引。
int spread_index_for_page(int page, bool cover_offset);

// 计算指定 spread 的槽位矩形。
// page_aspect：页图像宽/高（>0 时按 contain/fit-width 适配；<=0 时填满槽）。
// fit_width=true（g_cfg.comic_fit_width）：优先按槽宽适配，超出高度再 contain；
// false：整页 contain 居中（默认，双页并排不裁切）。
SpreadLayout compute_spread(int page_count, float view_w, float view_h,
                            float page_aspect, bool cover_offset, bool rtl,
                            bool fit_width, int spread_index,
                            float gap = 10.0f);

// ------------------------------------------------------------
// F18 竖排排版（vertical-rl 语义：列从右向左，列内自上而下）
//
// 本模块只产出几何；宿主/测试经 render::IRenderTarget::draw_text 逐字形绘制，
// 因此是"真实渲染"而非仅开关。CJK 全角字符直立堆叠；ASCII 拉丁/数字默认也
// 直立堆叠（text-orientation: upright 兜底），latin 标记供宿主未来做 90° 旋转。
// ------------------------------------------------------------
struct VerticalGlyph {
    uint32_t cp = 0;
    float x = 0.0f;   // 字形左上角 x（DIP，draw_text 口径）
    float y = 0.0f;   // 字形顶部 y（DIP）
    bool latin = false;
};

struct VerticalColumn {
    float x = 0.0f;                 // 列左边缘 x
    float top = 0.0f;
    float bottom = 0.0f;
    std::vector<VerticalGlyph> glyphs;
};

struct VerticalLayout {
    std::vector<VerticalColumn> columns;  // 阅读顺序：index 0 = 最右列
    float width = 0.0f;                   // 内容总宽（含列间距）
    float height = 0.0f;                  // 列高
};

// 解码 UTF-8 为码点序列（非法字节按 U+FFFD 替换，不抛异常）。
std::u32string decode_utf8(const std::string& utf8);

// CJK 标点/全角符号判定（竖排需做标点偏移与全角步进）。
bool is_cjk_punctuation(uint32_t cp);

// 竖排布局。
// text：UTF-32 码点；col_height：单列可用高度（DIP）；font_size：字号（DIP）；
// line_height：行距倍数（如 1.8）；col_gap：列间距（DIP）；
// origin_right_x：内容区右边缘 x（通常 = 视口宽 - 右边距），首列从该位置向左排；
// upright_latin：true=拉丁直立堆叠（默认），false=标记 latin 供旋转。
VerticalLayout layout_vertical(const std::u32string& text,
                               float col_height, float font_size,
                               float line_height, float col_gap,
                               float origin_right_x,
                               bool upright_latin = true);

// ------------------------------------------------------------
// F5 EPUB FXL 固定版式适配
//
// FXL 页按原始 CSS 像素尺寸（viewport width/height）排版，宿主按视口等比缩放、
// 禁用重排；dual=true 时与 F6 双页联动（两页并排，各占半宽）。
// ------------------------------------------------------------
struct FxlFit {
    float scale = 1.0f;       // 建议缩放（原始页 px → 视口 DIP）
    float page_w = 0.0f;      // 缩放后页宽
    float page_h = 0.0f;      // 缩放后页高
    float draw_x = 0.0f;      // 主槽（左/先读位）绘制左上角 x
    float draw_y = 0.0f;
    float slot_w = 0.0f;      // 单槽宽（双页时为半宽）
    float slot_h = 0.0f;
    bool dual = false;
};

FxlFit compute_fxl_fit(float page_w, float page_h,
                       float view_w, float view_h,
                       bool dual, float gap = 10.0f);

// ------------------------------------------------------------
// 阅读视图偏好（F6 双页 / F18 竖排 / F5 双页联动）
//
// AppSettings（app/ 域）本批不可改，且其 TOML 保存会丢弃未知键，故独立 ini
// 持久化到 plat::config_dir()/reading_view.ini。F8 速度与 F6 RTL 复用既有
// AppSettings.autoscroll_px / comic_rtl（已持久化），不在此重复。
// ------------------------------------------------------------
struct ReadingViewPrefs {
    bool two_page = false;   // F6 双页模式总开关（漫画/PDF/EPUB 双栏）
    bool vertical = false;   // F18 竖排排版开关
    bool fxl_dual = true;    // F5 FXL 是否联动 F6 双页

    static ReadingViewPrefs load();
    void save() const;
};

} // namespace reading
