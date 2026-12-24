// ============================================================
// reading_layout.h —— 阅读体验功能批 E1 中性布局/状态模块
//
// 覆盖功能（docs/audit-parts/03-build-structure-features.md §3.2）：
//   F8 自动滚屏：AutoScrollController 纯状态机（恒速步进/暂停恢复/交互暂停/边界）
//   F6 双页模式：compute_spread 漫画/PDF 双页并排几何（封面单页偏移 + RTL 顺序）
//   F18 竖排排版：layout_vertical 中文 vertical-rl 列布局（列从右向左、标点行距）
//   F5 EPUB FXL：compute_fxl_fit 固定版式原始尺寸缩放（单页/双页联动）
//   视图偏好：ReadingViewPrefs 持久化（setting.toml [reading_view] 节）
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
    union { float w = 0.0f; float width; };
    union { float h = 0.0f; float height; };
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

// ---- P3 跨页连续：行单元（连续滚动把一行两页当作一个单元）----
// 行成员（0 基页号；out_pages[1] = -1 表示空槽）。封面偏移时第 0 行仅封面，
// 末页奇数时对侧为空。返回成员数（0/1/2）。compute_spread 复用同一配对规则。
int spread_row_pages(int row_index, int page_count, bool cover_offset, int out_pages[2]);

// 连续行矩形：两槽按槽宽适配（fit-width，不做 contain——contain 会让每行高等于
// 视口高，连续滚动即失去意义），行高 = max(槽内绘制高) + 2*margin。
// aspects[i] 对应第 i 个成员（0 = 先读位）；aspect <= 0 表示未知，该槽不占高度。
// 槽的 y 相对行顶；行在全局坐标中的位置由调用方按 prefix(row) - g 决定。
struct SpreadRowLayout {
    SpreadSlot slots[2];
    int slot_count = 0;
    float row_h = 0.0f;
};
SpreadRowLayout compute_spread_row(float view_w, const int pages[2], const float aspects[2],
                                   int slot_count, bool rtl, float gap = 10.0f);

// ------------------------------------------------------------
// F18 竖排排版（vertical-rl 语义：列从右向左，列内自上而下）
//
// 本模块只产出几何；宿主/测试经 render::IRenderTarget::draw_text 逐字形绘制，
// 因此是"真实渲染"而非仅开关。CJK 全角字符直立堆叠；ASCII 拉丁/数字默认也
// 直立堆叠（text-orientation: upright 兜底），latin 标记供宿主未来做 90° 旋转。
// ------------------------------------------------------------
// 竖排标点/字形度量回调（G10①：按字体实际 metrics 精调居中；布局层保持纯函数，
// 不直接依赖 Skia）。实现方可由 Skia 字形 bounds / 字体度量计算后回填。
// 口径（均以 em = font_size 为单位的比例）：
//   advance_em  —— 列内纵向步进占 em 比例（1.0=满 em；连续标点可压缩到 <1）
//   center_y_em —— 标点在 em 框内的纵向居中偏移（正=下移）；替换旧固定 +0.10em
//   side_em     —— 列宽方向（横向）偏移（正=向右），供标点靠列侧对齐
struct VerticalPunctMetrics {
    float advance_em = 1.0f;
    float center_y_em = 0.0f;
    float side_em = 0.0f;
};

// 竖排标点三回退（SIMP-10 §5）：vert/vrt2 → U+FE1x/FE3x 竖排表现形 → 旋转 90°。
// form：0=原字形直立（最终兜底/非标点）1=OpenType vert/vrt2 替换字形
//       2=Unicode 竖排表现形（cp 已是 U+FE1x/FE3x）3=旋转 90° 兜底
struct VerticalFormResult {
    uint32_t cp = 0;      // 0 = 未替换（沿用原码点）
    uint32_t glyph = 0;   // form==1 时的替换字形 id
    uint8_t form = 0;
};

// 码点 → Unicode 竖排表现形（U+FE1x/FE3x）；无对应返回 0。
uint32_t vertical_punct_form(uint32_t cp);
// 无竖排字形时应旋转 90° 的标点（括号/引号/破折号/省略号类）。
// 句读（、。，：；！？）不旋转，走靠右上定位。
bool is_vertical_rotatable_punct(uint32_t cp);

// 竖排阶段 1 边界：章节含图/表/MathML/SVG 等块级图形元素时整章回退横排
//（不做假竖排、不静默丢内容）。纯标签扫描，大小写不敏感。
bool html_has_vertical_unsupported(const std::string& html);

class IVerticalMetrics {
public:
    virtual ~IVerticalMetrics() = default;
    // 返回码点在指定字号下的竖排度量；font_size 为 DIP 字号。
    virtual VerticalPunctMetrics vertical_metrics(uint32_t cp, float font_size) const = 0;
    // 竖排字形形式解析（三回退，字体相关）。默认不替换（直立原字形），
    // 布局层因此不依赖渲染后端；宿主 provider 按真实字面回填。
    virtual VerticalFormResult vertical_glyph_form(uint32_t cp, float font_size) const {
        (void)cp;
        (void)font_size;
        return VerticalFormResult{};
    }
};

struct VerticalGlyph {
    uint32_t cp = 0;
    uint32_t gid = 0;    // form==1 时由字体探测得到的替换字形 id
    uint8_t form = 0;    // VerticalFormResult::form
    float x = 0.0f;   // 字形左上角 x（DIP，draw_text 口径）
    float y = 0.0f;   // 字形顶部 y（DIP）
    bool latin = false;
    // G8/G9/G10 附加几何（宿主 draw_text 时叠加到 x/y；未接消费端前默认 0）：
    float dx = 0.0f;        // 横向附加偏移（DIP，列宽方向：悬挂/靠侧对齐）
    float dy = 0.0f;        // 纵向附加偏移（DIP，列内方向：metrics 居中/悬挂突出）
    float advance_em = 1.0f; // 本字形纵向步进占 em 比例（G9 连续标点压缩）
    int hang = 0;           // 悬挂角色：0=无；1=列首上挂（闭合标点）；2=列底下挂（开括号）
    // 本字形对应源文本（UTF-8）的字节偏移。命中测试/选区/查找跳转共用这一份索引：
    // 没有它，三者会各自去估算「第几列第几字」，必然与绘制漂移。
    std::size_t source_offset = 0;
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
    // 单列槽宽（全角 em）。命中/选区/查找一律读这里，不要再自己按字号算一遍——
    // 「绘制用一份、命中用另一份」正是竖排点击整体错列的根因。
    float column_width = 0.0f;
};

// 解码 UTF-8 为码点序列（非法字节按 U+FFFD 替换，不抛异常）。
std::u32string decode_utf8(const std::string& utf8);

// 解码同时给出每个码点在源串里的字节偏移（selection/hit 用）。
// 非法字节替换为 U+FFFD，偏移仍指向该字节本身，保证偏移单调递增、可回查。
void decode_utf8_offsets(const std::string& utf8, std::u32string& out,
                         std::vector<std::size_t>& offsets);

// CJK 标点/全角符号判定（竖排需做标点偏移与全角步进）。
bool is_cjk_punctuation(uint32_t cp);

// F18 竖排禁则（kinsoku）：
// 行首禁则——闭合标点/小假名/长音符号不得居列首（column start = 列顶）；
// 行尾禁则——开括号/开引号不得居列尾（column end = 列底）。
// 覆盖中文常用标点集（含全角/半角与弯引号）及日文小假名。
bool is_kinsoku_no_start(uint32_t cp);
bool is_kinsoku_no_end(uint32_t cp);

// 竖排布局。
// text：UTF-32 码点；col_height：单列可用高度（DIP）；font_size：字号（DIP）；
// line_height：行距倍数（如 1.8）；col_gap：列间距（DIP）；
// origin_right_x：内容区右边缘 x（通常 = 视口宽 - 右边距），首列从该位置向左排；
// upright_latin：true=拉丁直立堆叠（默认），false=标记 latin 供旋转。
// metrics：可选字体度量回调（G10①）；nullptr 时走内置 Unicode 类别启发式回退。
// source_offsets：与 text 等长的源字节偏移（可为 nullptr，此时 source_offset 退化为
// 码点序号）。**刻意不给默认值**：生产路径必须显式决定，别让「有索引/无索引」被静默忽略。
VerticalLayout layout_vertical(const std::u32string& text,
                               float col_height, float font_size,
                               float line_height, float col_gap,
                               float origin_right_x,
                               bool upright_latin,
                               const IVerticalMetrics* metrics,
                               const std::vector<std::size_t>* source_offsets);

// 纯几何便捷入口（无源索引）：只给布局几何断言用，source_offset 退化为码点序号。
// 生产绘制路径不要用这个——它不带命中/选区需要的字节偏移。
inline VerticalLayout layout_vertical_geometry(const std::u32string& text,
                                               float col_height, float font_size,
                                               float line_height, float col_gap,
                                               float origin_right_x,
                                               bool upright_latin = true,
                                               const IVerticalMetrics* metrics = nullptr) {
    return layout_vertical(text, col_height, font_size, line_height, col_gap, origin_right_x,
                           upright_latin, metrics, nullptr);
}

// ------------------------------------------------------------
// F6/① EPUB 流式双栏（horizontal LTR 分栏，供离屏断言与宿主切片契约对照）
//
// 宿主真实路径用 litehtml 半宽排版 + 同一文档两次纵切片（paint_flow_spread）；
// 本中性函数产出确定性的"逐字分栏几何"，使"左右栏内容连续、无重叠/截断"可在
// 无 GUI 下经 Skia 像素断言验证。阅读顺序：column 0 = 左栏，其后向右；
// 栏内自上而下、自左而右。CJK/全角按 1em 步进，ASCII 按 0.5em。
// ------------------------------------------------------------
struct FlowGlyph {
    uint32_t cp = 0;
    float x = 0.0f;   // 字形左上角 x（DIP）
    float y = 0.0f;   // 字形顶部 y（DIP）
    bool latin = false;
};

struct FlowColumn {
    float x = 0.0f;
    float top = 0.0f;
    float bottom = 0.0f;
    std::vector<FlowGlyph> glyphs;
};

struct FlowLayout {
    std::vector<FlowColumn> columns;  // index 0 = 左栏
    float width = 0.0f;
    float height = 0.0f;
};

FlowLayout layout_flow_columns(const std::u32string& text,
                               float col_width, float col_height,
                               float font_size, float line_height,
                               float col_gap, float origin_left_x,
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

// F5 ② FXL 相邻两 spine 完整双文档并排的槽位规划。
// 直接复用 F6 漫画 compute_spread 的槽位几何（封面单页偏移 + RTL 先读位 +
// 末页奇数空白槽），保证 FXL 双页与漫画双页一致。page_aspect = 原始页宽/高；
// spine_count = 书的 spine 总数；spread_index 为当前 spread（0 基）。
// 宿主据此把"当前 spine 文档"与"相邻 spine 文档"分别绘制到 slots[0]/slots[1]。
SpreadLayout compute_fxl_spread(int spine_count, float view_w, float view_h,
                                float page_aspect, bool cover_offset, bool rtl,
                                int spread_index, float gap = 10.0f);

// ------------------------------------------------------------
// 分页设计 B：单页严格分离 / 连续页带（两轴组合的中性几何；零 wx/litehtml 依赖）
//
// 页布局四模式（layout_mode）与翻页轴（[reading_view] continuous 布尔键）正交，
// 组合语义固定如下（旧 [view] page_mode 只作镜像：continuous=0→1、=1→0）：
//   layout_mode=0 Single：本节几何生效，上方三条 spread 通道全部不激活。
//     - continuous=false Paged → compute_single_page_view：当前页 contain 居中适配视口，
//       视口只含这一页（相邻页不绘制、背景填留白），翻页 ±1 页（spine）。
//     - continuous=true Continuous → compute_continuous_strip：所有页按文档高度纵向
//       无缝堆叠（top[i+1]==top[i]+height[i]），可连续滚动跨页。
//   layout_mode=1/2/3 Facing/Book/Comic：仍走上方 compute_spread /
//     compute_fxl_spread 双页通道（含封面偏移/RTL/适宽派生），不读本节几何；
//     continuous 只决定整 spread 定位还是连续滚动（宿主既有行为，语义不变）。
// 页族书（CBZ/CBR/PDF/DjVu）每 spine = 一页；流式书单页仍按视口高切页。
// ------------------------------------------------------------
// 单页 contain 适配：返回页在视口中的矩形（DIP）。margin 只在可用区内限制缩放，
// 页始终在完整视口内居中；保证 x>=0 && y>=0 && x+w<=view_w && y+h<=view_h。
struct PageViewFit {
    float scale = 1.0f;   // 页原始尺寸 → 视口缩放（contain，不裁剪）
    float x = 0.0f;       // 视口内页矩形左上角
    float y = 0.0f;
    float w = 0.0f;       // 视口内页矩形尺寸
    float h = 0.0f;
};
PageViewFit compute_single_page_view(float page_w, float page_h,
                                     float view_w, float view_h,
                                     float margin = 0.0f);

// 连续页带：页按顺序自上而下无缝堆叠，相邻页边界无空隙（gap 恒 0）。
struct ContinuousPage {
    float top = 0.0f;     // 文档纵向坐标（0 基）
    float height = 0.0f;  // 该页在条带中的高度
};
struct ContinuousStrip {
    std::vector<ContinuousPage> pages;
    float total_height = 0.0f;
};
ContinuousStrip compute_continuous_strip(const std::vector<float>& page_heights);
// 文档 y 落在第几页（0 基；负 y→0，越过末页→末页索引）。
int continuous_page_at(const ContinuousStrip& strip, float y);
// 第 index 页顶部的文档 y（越界钳到首/末页）。
float continuous_page_top(const ContinuousStrip& strip, int index);

// ------------------------------------------------------------
// 阅读视图偏好（F6 双页 / F18 竖排 / F5 双页联动 / 分页设计 A1 页布局四模式）
//
// 持久化到 setting.toml [reading_view] 节（toml++ 读写，与 AppSettings 同一
// 配置文件同键；AppSettings 侧镜像同值，保证 save_global 不丢节）。旧独立
// reading_view.ini 首次 load 时自动迁移并删除。F8 速度与 F6 RTL 复用既有
// AppSettings.autoscroll_px / comic_rtl（已持久化），不在此重复。
//
// 页布局四模式（docs/ui-pagination-design-2026-12-02.md §2.2/§3.1，A1 归一）：
//   0=单页 Single / 1=双页 Facing / 2=书籍视图 Book / 3=漫画 Comic。
// two_page/cover_offset/rtl/fit_width 等通道参数由模式派生（two_page_active /
// cover_offset_active），不再各自为独立开关。旧键 two_page/vertical/fxl_dual
// 过渡期双写保留（A2）：two_page 镜像 = layout_mode!=0，其余语义不变。
// ------------------------------------------------------------
struct ReadingViewPrefs {
    // 页布局模式（0..3，钳制）；持久键 [reading_view] layout_mode。
    int layout_mode = 0;     // 默认单页
    bool vertical = false;   // F18 竖排排版开关（独立修饰项，不并入模式）
    bool fxl_dual = true;    // F5 FXL 是否联动 F6 双页
    // 过渡期双写镜像：启动/保存时由 layout_mode 派生（= layout_mode != 0）。
    // 存量读取路径（诊断/测试）继续可用；新代码请用 two_page_active()。
    bool two_page = false;

    // 分页设计 B：连续/分页正交布尔轴（setting.toml [reading_view] continuous）。
    // false=分页（一页一屏严格分离）；true=连续（滚动渲染、页连续排布）。
    // 与四模式自由组合：Single+Paged=SumatraPDF 单页，Single+Continuous=连续页带。
    // 缺键时 A2 迁移从旧 [view] page_mode 派生（0→continuous）；新档默认 false。
    bool continuous = false;
    bool paged() const { return !continuous; }

    // A1 派生：三 spread 通道共用的双页总开关（Facing/Book/Comic 均为双页类）。
    bool two_page_active() const { return layout_mode != 0; }
    // A1/A3 派生：封面偏移配对（Book/Comic=true：封面单槽 + (2,3)(4,5)…）。
    // Facing=false：直接 (1,2)(3,4)… 配对。流式双栏通道 v1 恒 false（§8.1）。
    bool cover_offset_active() const { return layout_mode == 2 || layout_mode == 3; }

    // 派生旧字段镜像（load/save 内部同步用）。
    void sync_derived() { two_page = (layout_mode != 0); }

    // P1a：脏标志——仅生产调用方 snapshot_save_active 依此决定是否落盘，
    // 消除每 tick 全量重写 setting.toml 与跨标签覆写。load() 返回的对象
    // dirty 恒为 false（加载不算用户改动）；setter 置 true，save() 成功后清零。
    mutable bool dirty = false;

    // book_key 为空 → 全局 [reading_view] 节（默认/迁移口径，旧调用零改动）；
    // 非空 → [reading_view_<fnv1a>] 分节，实现 per-book 偏好隔离。
    // legacy_key：旧版本按原始路径生成的节键。新键缺节时回落读取历史节
    // （升级兼容读；不迁移不删旧节，用户下次改设置时自然写新节）。
    static ReadingViewPrefs load(const std::string& book_key = std::string(),
                                 const std::string& legacy_key = std::string());
    void save(const std::string& book_key = std::string()) const;
};

// ------------------------------------------------------------
// C5/C6：spread / RTL 选区槽位反算（纯几何，供宿主把屏幕选区映射到各槽文档坐标）
// 槽位矩形为视口 DIP；RTL 只影响 page 顺序，不影响矩形相交。
struct RectF { float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f; };
struct SlotSel {
    int   slot = 0;
    float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;   // 槽位局部坐标（相对槽左上角）
};

// 统一坐标矩形对每个槽位求交，返回槽位局部矩形（无相交的槽不返回）。
std::vector<SlotSel> map_rect_to_slots(const RectF& rect,
                                       const std::vector<RectF>& slots);

// ------------------------------------------------------------
// ------------------------------------------------------------
// cont：页族连续 clamp / 进度纯模型（无 wx / litehtml 依赖）
// ------------------------------------------------------------
namespace cont {

// 可滚上限（文档 px）：Single+Continuous 页族书的 scroll_y 是跨页滑动窗口，
// 上限 = 当前章 + 下一章总高 - 视口高；其余模式（分页/流式/FXL 等）仍是
// 章内 [0, cur_h - vh]。宿主所有 clamp 出口共用此口径，避免"滚动推进后
// 又被章内上限吃掉"的真机缺陷（滚轮逐档推进零响应即此因）。
float band_max_scroll(float cur_h, float next_h, float vh, bool continuous_stack);

// 全书虚拟进度（0..1）：章序号 + 章内虚拟位置比例，除以总章数。
// scroll 为相对当前章顶的偏移；末章（has_next=false）用章内可滚跨度做分母，
// 保证末页可达 100%，与 statusbar 既有 (spine+ratio)/n 口径一脉相承。
float band_progress(int spine, float scroll, float cur_h, float vh,
                    bool has_next, int spine_count);

// ---- S-3：滚动模式（宿主单点判定 → 纯模型）----
// 旧实现的连续态由三条并列门控（single_page_geometry / continuous_handoff /
// fxl_continuous）分别判定，每加一类书都要在多处补 || 分支。本枚举把三条收敛为
// 一个判定结果：宿主只解析一次，纯模型只接收模式。
enum class ScrollMode {
    None,          // 非连续：滚动被当前章/页高钳制（章内口径）
    PagedStack,    // 页族书连续：每 spine 一页，页按页高平铺（跨页窗口）
    ChapterStream, // 流式文本连续：三章带坐标搬运（跨章窗口）
    FxlStack,      // FXL 固定版式连续：页按 fit-width 平铺（跨页窗口）
    SpreadStack   // P3 跨页连续：单元 = 行（1~2 个 spine），行按槽宽适配纵向平铺
};

inline bool mode_continuous(ScrollMode m) { return m != ScrollMode::None; }

// textBand：章节流与 FXL 的邻页按「文档 px + zoom 变换」绘制（与当前页同款
// 排版口径）；页族书邻页走单页 contain 分支。
inline bool mode_text_band(ScrollMode m)
{
    return m == ScrollMode::ChapterStream || m == ScrollMode::FxlStack;
}

// 单一上限出口（纯模型）：所有滚动钳制共用这一口径。
//   连续模式：上限 = 当前段高 + 下一段高 − 视口高（跨段滑动窗口）；
//   非连续  ：上限 = 当前段高 − 视口高（章内）。
// 有下一段时上限不得低于晋升阈值 cur_h：下一段比视口短时 limit<cur_h 会把
// scroll 钳在晋升点之下 → 永远到不了晋升点（Dramatic Portrait 扉页短章实测）。
inline float scroll_limit(float cur_h, float next_h, float vh, ScrollMode mode)
{
    const float h = std::max(1.0f, cur_h);
    const float v = std::max(1.0f, vh);
    if (!mode_continuous(mode)) return std::max(0.0f, h - v);
    float lim = std::max(0.0f, h + std::max(0.0f, next_h) - v);
    if (next_h > 0.0f) lim = std::max(lim, h);
    return lim;
}

} // namespace cont

} // namespace reading
