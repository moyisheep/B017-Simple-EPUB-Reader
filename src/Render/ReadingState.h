#pragma once

// ReadingState.h —— 阅读相关状态的唯一来源：值 + 单调版本号 + 字段掩码。
//
// 为什么有这个文件（缺陷史）：影响排版的项（字号/行距/版心宽/字体族/标点挤压/
// 中西文间距/段距/缩进/对齐/主题/视图模式）历史上分散在四处：AppSettings、每标签
// ReadingViewPrefs、会话快照、以及各处私有缓存。每个消费者各自手写一份「我关心
// 哪些字段」的清单，漏一项的后果不是崩溃而是**设置项存在但不生效**：
//   * 字体族：doc 缓存比较里少比了 font_name → 换字体后不重排；
//   * 中西文间距：宽度缓存键不含间隙状态 → 改了间距墨迹不变；
//   * 版心宽：宽模式没进缓存键 → 切「适应窗口」没反应；
//   * 标点挤压：挤压开关没进度量键 → 开关拨了行宽不变。
// 每一次都要半天排查，因为它们全都静默。
//
// 本模块把「哪些字段影响什么」收敛成一张表，并给出唯一的指纹：
//   * StateField            单一枚举，每个可调项一位；
//   * effect_of(field)      该字段变更需要的失效类别（重排/度量/主题/重绘/视图）；
//   * layout_key(values)    所有影响版式与度量的字段的指纹。文档缓存、章度量缓存、
//                           宽度缓存、持久化度量表**只认这一个键**，不再各自手写
//                           字段清单 —— 新增字段只要进表，所有缓存自动跟着失效；
//   * build_typography_css  唯一的正文样式生成器（App 与测试共用同一份）；
//   * punct_step_em         相邻全角标点水平步进的唯一口径（测量与绘制同源）。
//
// 消费者（布局、文档缓存、度量缓存、主题、绘制）只保存 (generation, key) 两个数，
// 不保存字段副本；热路径只读 snapshot() 返回的不可变结构。
//
// 分层：本文件无任何第三方/平台依赖（纯标准库），Render/App/测试都能直接用。

#include <cstdint>
#include <string>

namespace reading {

// ------------------------------------------------------------
// 字段与掩码
// ------------------------------------------------------------

// 每个影响阅读输出的可调项一位（低位 0..63 留全给字段，方便直接当位掩码用）。
enum class StateField : std::uint8_t {
    FontSize = 0,       // 正文字号（px）
    LineHeight,         // 行距倍数
    DocumentWidth,      // 版心宽（px）
    WidthMode,          // 版心宽模式：0=适应窗口 1=固定宽度
    FontFamily,         // 正文字体族
    SizeOverride,       // 字号覆盖书内 CSS
    FamilyOverride,     // 字体族覆盖书内 CSS
    ParaSpacing,        // 段间距（px）
    FirstLineIndent,    // 首行缩进（em）
    Justify,            // 两端对齐
    CjkLatinSpacing,    // 中西文间隙（em）：只改绘制笔位，不改版式
    PunctCompress,      // 相邻全角标点挤压：改度量与断行
    Theme,              // 主题（配色）
    LayoutMode,         // 页布局四模式（单页/双页/书籍/漫画）
    Vertical,           // 竖排
    Continuous,         // 连续/分页
    WindowScale,            // 界面缩放（DIP 换算）
    CssEnabled,         // 书内 CSS 总开关
    Count
};

inline constexpr int kStateFieldCount = static_cast<int>(StateField::Count);
using StateMask = std::uint64_t;

constexpr StateMask field_bit(StateField f)
{
    return StateMask(1) << static_cast<unsigned>(f);
}

// 失效类别。一个字段可以同时属于多类（例如字号既改版式也改度量）。
enum StateEffect : unsigned {
    kEffectNone = 0,
    kEffectRelayout = 1u << 0,   // 文档需重建：createFromString + render
    kEffectMeasure = 1u << 1,    // 需清度量缓存：宽度缓存 + 章高度表
    kEffectTheme = 1u << 2,      // 需重取主题 token 并重画
    kEffectRepaint = 1u << 3,    // 只需重绘当前帧
    kEffectView = 1u << 4,       // 视图层需重组：槽位/缩放/滚动口径
};
inline constexpr unsigned kEffectAll = 0x1Fu;

// 该字段变更需要的失效类别（表驱动，或被测试逐一核对的唯一清单）。
unsigned effect_of(StateField f);
// 某类失效覆盖的字段集合（由 effect_of 推导，不另存一份清单）。
StateMask fields_of(unsigned effect);
// 变更位里是否含某类失效。
bool has_effect(StateMask changed, unsigned effect);
// 字段名（诊断与测试用例名用）。
const char* field_name(StateField f);
// 变更位 → 失效类别位（供宿主把掩码翻成 kSetEffect* 或直接派发）。
unsigned effects_of(StateMask changed);

// ------------------------------------------------------------
// 值
// ------------------------------------------------------------

// 所有影响阅读输出的值的容器。字段语义与 AppSettings 对应项一致；
// layout_mode/vertical/continuous 的权威归属仍是每标签 ReadingViewPrefs，
// 这里在 publish 时合成，只为让指纹与失效路径看见它们（不持久化）。
struct ReadingValues {
    int font_size = 16;
    float line_height = 1.5f;
    int document_width = 600;
    int width_mode = 1;
    std::string font_family = "Georgia";
    // 中文字面（CJK 区段）：排在西文族之后、通用族之前，拉丁仍命中西文族。
    std::string cjk_font = "Microsoft YaHei";
    bool size_override = false;
    bool family_override = false;
    int para_spacing_px = 0;
    float first_line_indent_em = 2.0f;
    bool justify = true;
    float cjk_latin_spacing_em = 0.0f;
    bool punct_compress = true;
    int theme_id = 0;
    int layout_mode = 0;
    bool vertical = false;
    bool continuous = false;
    int ui_scale = 0;
    bool css_enabled = true;

    // 逐字段比较，返回变更位（0 = 完全相同）。浮点按显示精度量化为整数比较，
    // 避免 1.4999999 与 1.5 因存储往返被判成变更后反复重排。
    StateMask diff(const ReadingValues& other) const;
};

// ------------------------------------------------------------
// 指纹
// ------------------------------------------------------------

// 版式/度量指纹：所有进 effect_of 含 Relayout 或 Measure 的字段。
// 文档缓存、章高度表、宽度缓存失效判断、度量表持久化键共用这一条。
std::uint64_t layout_key(const ReadingValues& v);
// 绘制指纹：含只影响绘制的字段（中西文间隙/标点挤压/主题/字体族）。
std::uint64_t paint_key(const ReadingValues& v);
// 主题指纹：决定配色 token 的字段。
std::uint64_t theme_key(const ReadingValues& v);
// 书籍键（书内覆盖层用）：路径 + 文件尺寸 + 修改时间 → FNV-1a64。
std::uint64_t book_key(const std::string& path, std::uint64_t file_size,
                       std::uint64_t file_mtime);
// 书籍键的十六进制串（setting.toml 节键）。
std::string book_key_hex(std::uint64_t key);

// ------------------------------------------------------------
// 快照 + 状态根
// ------------------------------------------------------------

// 不可变快照：热路径只读这一份，不再各存副本。
struct Snapshot {
    ReadingValues values;
    std::uint64_t generation = 0;      // 单调递增；每次真实变更 +1
    StateMask changed = 0;             // 本代变更位（构造时为初始全量）
    std::uint64_t layout = 0;          // layout_key
    std::uint64_t paint = 0;           // paint_key
    std::uint64_t theme = 0;           // theme_key
};

class ReadingState {
public:
    const Snapshot& snapshot() const { return m_current; }
    std::uint64_t generation() const { return m_current.generation; }

    // 首次发布：初始化为全量变更（调用方据此完成首帧构建）。
    void reset(const ReadingValues& values);
    // 发布新值；无实际变化返回 0 且 generation 不变。否则 generation+1 并返回变更位。
    StateMask publish(const ReadingValues& values);

private:
    Snapshot m_current;
};

// ------------------------------------------------------------
// 唯一派生出口
// ------------------------------------------------------------

// 正文排版样式（单一来源）：App 的 build_user_css 与「每个设置项一条生效断言」
// 的测试共用本函数，任何字段的接线只在此处发生一次。
// body_margin: "0"（页族书/分页贴边）或 "16px"（流式默认边距），按原样拼进 CSS。
// force_body_leading：正文行距是否强制覆盖书内声明。FXL 与竖排由调用方传 false
// （那两条链的垂直节奏由书页/列距决定，不能被正文行距改写）。
// device_scale：1 CSS px 折多少设备像素（界面/DPI 缩放，恒 ≥1）。行高必须先在
// 设备像素上取整，否则相邻行距会出现 1 px 交替（见 .cpp 注释）。
std::string build_typography_css(const ReadingValues& v, const std::string& body_margin,
                                 bool force_body_leading = true,
                                 float device_scale = 1.0f);

// 中西文间隙的像素值（em × 字号）。绘制侧唯一出口。
float cjk_latin_gap_px(const ReadingValues& v);

// 相邻全角标点的水平步进（em）。开启挤压时，连续出现的第二个及以后的全角标点
// 压到 kPunctStepCompressedEm；关闭时一律 kPunctStepNormalEm。
// 这是水平方向挤压的唯一口径（测量与绘制必须共用），竖排列宽口径见
// ReadingLayout 的 kPunctRepeatAdvanceEm（不同坐标轴，语义独立）。
inline constexpr float kPunctStepNormalEm = 1.0f;
inline constexpr float kPunctStepCompressedEm = 0.5f;
bool is_cjk_punct(std::uint32_t cp);
float punct_step_em(bool compress, std::uint32_t prev_cp, std::uint32_t cur_cp);

// ------------------------------------------------------------
// 文字索引（查找/划选用的「文档坐标 ↔ 扁平文本偏移」映射）的有效性判据
// ------------------------------------------------------------
//
// 索引只在文档几何不变时有意义。旧实现只比文档指针（`ix.doc == doc`），而设置
// 变化会重建文档：旧 shared_ptr 释放后新文档**常在同一地址重新分配**，指针相等
// 就冒充「同一个版式」，于是改段距/版心/字号后索引仍指向旧几何——
// 症状是「搜索命中位置偏移、划选高亮错行」。
// 现在键 = 文档指针 + 版式指纹 + 章序号，且只有这一个实现（宿主与测试共用）。
struct IndexKey {
    const void* doc = nullptr;
    std::uint64_t layout = 0;
    int spine = -1;
};

inline bool index_key_current(const IndexKey& cached, const IndexKey& now)
{
    return cached.doc != nullptr && cached.doc == now.doc &&
           cached.layout == now.layout && cached.spine == now.spine;
}

// ------------------------------------------------------------
// 书内覆盖层（全局默认 + 一本书的覆盖）
// ------------------------------------------------------------

// 一本书的覆盖项。use_custom=false 时 values 一律被忽略（改回全局默认即生效），
// book_path 只用于「书被删掉后清掉覆盖」的残留清理。
struct BookOverride {
    bool use_custom = false;
    std::string book_path;
    ReadingValues values;
};

// 生效值：use_custom 时整份取覆盖，否则取全局。ov 为空等价于「无覆盖」。
ReadingValues resolve(const ReadingValues& global, const BookOverride* ov);

} // namespace reading
