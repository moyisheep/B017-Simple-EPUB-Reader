#pragma once

// ============================================================================
// C2 主题系统：token 化颜色（报告 05 设计）。
// 一份定义 → ColorRGBA8（UI 面板色）与 Color4F（正文渲染）双视图。
// 预设：light / sepia / dark / green / contrast；夜间模式（night_mode）保留为
// theme_id 的旧别名（== dark），旧代码路径零改动继续工作。
// ============================================================================

#include "ColorTypes.h"   // Color4F / ColorRGBA8（Core/App 共用的可移植颜色 POD）

#include <memory>

namespace theme {

// token 清单（详见 docs/analysis/05-ui-ux.md C 节）
// B1：面板视图色收口为可移植 ColorRGBA8（A,R,G,B 序）；消费点在使用处转
// 中性 UI 类型，头文件不依赖任何平台头文件。
// 禁止控件名（menu_/popup_/find_/toc_/btn_/dialog_/card_）。状态在 custom_theme::build() 里派生。
struct ThemeTokens {
    ColorRGBA8 window_bg;        // 窗口/面板背景（TocPanel/StatsPanel/FontPanel/查找条）
    ColorRGBA8 text_primary;     // 主文字
    ColorRGBA8 text_secondary;   // 次要文字
    ColorRGBA8 accent;           // 强调色（替代 #eea566）
    ColorRGBA8 border;           // 边框
    ColorRGBA8 hover_bg;         // 悬停行
    ColorRGBA8 selection_bg;     // 选中行（目录；运行期由 derive_surface_tokens 覆盖为 accent_soft）
    // 文档区滚动条为 wx 原生标准件，平台绘制、随 Appearance 亮暗适配，不占主题 token。
    // v2：查找浮层样式（右上角弹出；背景/常态描边/聚焦描边，聚焦取 accent 变体）。
    ColorRGBA8 find_popup_bg;
    ColorRGBA8 find_popup_border;
    ColorRGBA8 find_popup_focus;
    // v2：状态栏底色（第三层面板：介于窗口层与正文层之间）；文字两级沿用
    // text_primary（章节/主字段）与 text_secondary（右侧排版元信息）。
    ColorRGBA8 status_bg;
    Color4F content_bg;        // 正文背景（可移植渲染色）
    // UI 重设计批 1：派生面色（由 derive_surface_tokens 按 window_bg/accent/
    // text_primary 计算，五套预设与自定义主题口径一致，不需各自手写）。
    ColorRGBA8 accent_soft;    // 选中行淡底 = mix(window_bg, accent, 0.14)
    ColorRGBA8 track_bg;       // 进度轨/未选中指示 = mix(window_bg, text_primary, 0.10)
    // v7：正文搜索「当前命中」底。与 accent_soft（选区）分开，因为两者语义不同：
    // 选区是「我圈的内容」（瞬时、可随手取消），命中是「系统指给我看的」（要能一眼
    // 找到）。混同会导致「想调命中强度就得连选区一起动」。alpha 固定 140（token 自带，
    // 不透明度随 token 走，渲染侧不再硬编码），保证与正文底色的明度差 ≥ 20/255。
    ColorRGBA8 hit_bg;         // = mix(window_bg, accent, 0.34)，alpha 140

    // v3（UI 设计规范 docs/design/ui-style.md §4.3）：语义色与第三级文字。
    // text_muted / danger / warning / success 必须逐预设硬写（语义色不能靠混合得出）；
    // surface_sunken / rule_strong 由 derive_surface_tokens 派生，自定义主题也自动正确。
    ColorRGBA8 text_muted;     // = ink-3 微型注释、页码（≥4.5:1，不用于正文）
    ColorRGBA8 rule_strong;    // 区块边线（派生于 window_bg/text_primary）
    ColorRGBA8 border_control; // 控件边界（输入框/按钮/复选）：对底色 ≥3.0（WCAG 1.4.11）
    ColorRGBA8 surface_sunken; // 下陷块底（细节块/轨道，派生于 window_bg/text_primary）
    ColorRGBA8 danger;         // 错误标记、错误码
    ColorRGBA8 warning;        // 警告、截断提示
    ColorRGBA8 success;        // 完成、校验通过

    // v5（SIMP-43 目录批，决策表 C 组）：目录三级文字栈 + 发丝线。
    // 命名按语义级别（不出现控件名，遵守本文件的命名禁令），值由 derive_toc_tiers()
    // **单源**算出：五套预设走锁定 hex，自定义主题按 bg_row_active 的 CR 二分夹紧。
    ColorRGBA8 ink_1;          // 一级文字（T1，depth 0）
    ColorRGBA8 ink_2;          // 二级文字（T2，depth 1）
    ColorRGBA8 ink_3;          // 三级文字（T3，depth ≥2；L4/L5 同档）
    ColorRGBA8 rule_hairline;  // 1 设备像素发丝线（写实色，运行期不做 α）
    ColorRGBA8 accent_hit;     // 命中文字色 = mix(accent, text_primary, k)，k 反解到 CR(·, accent_soft) ≥ 4.8

    // v4（C6「设计从长远看」）：系统级语义 token，纯新增、不改既有字段名。
    // 命名只按「类别_级别」，**不出现任何控件名**——加了 menu_hover 就会一路长出
    // toc_hover / btn_hover / tab_active，每个控件各漂一点，第四套主题要重挑几十个值。
    // 状态色在 custom_theme::build()/五套预设里**算好存起来**，绘制点只读、不做逐帧混合。
    ColorRGBA8 bg_elevated;   // 抬升面：菜单/弹层/对话框底（比 window_bg 高一层）
    ColorRGBA8 bg_row_active; // 列表当前项整行底（比 hover 重一档，不含强调色）
    ColorRGBA8 focus_ring;    // 焦点环（独立 token：Paper #3C3C3C ≠ accent #1F1F1F；2 DIP、α=1.0）
    ColorRGBA8 shadow_rgb;    // 弹层阴影色（alpha 由 Elevation 给，不另存 token）
    bool is_dark = false;     // 亮暗标志：阴影强度/叠色方向只读它，不各自判亮度

    // 字段数守卫：所有 token 只有 ColorRGBA8 与唯一的 Color4F 两种形态且无填充，
    // 因此 sizeof 可反推字段数。新增字段必须同步 +1，否则下面的 static_assert
    // 编译失败——v3 加 token 时五套预设的聚合初始化没跟上，导致 text_muted 变
    // (0,0,0,0) 整片不可见，这条守卫就是为那次事故加的。
    // v4：末尾多了 bool is_dark（结构体按 4 字节对齐补齐，故 +sizeof(int)）。
    static constexpr int kFieldCount = 31;
};

static_assert(sizeof(ThemeTokens) ==
                  (ThemeTokens::kFieldCount - 1) * sizeof(ColorRGBA8) + sizeof(Color4F) +
                      sizeof(int),
              "ThemeTokens 字段数变了：请同步 kFieldCount、五套预设的逐字段赋值与 test_theme_tokens");

// ---- 抬升：三档（v4，C6）----------------------------------------------------
// 只描述「这一层离画布多远」，底色/描边/阴影强度全部来自已经算好的 token，
// 绘制点不挑 hex、不做逐帧混合（混合结果存进 token，可被单测锁住）。
enum class Elevation : int { Flat = 0, Raised, Overlay };

//   Flat    = bg_canvas，无框无影
//   Raised  = window_bg + 1 DIP border（border_subtle）
//   Overlay = bg_elevated + 1 DIP rule_strong（border_strong 角色）+ 阴影 shadow_rgb
struct SurfaceSpec {
    ColorRGBA8 fill;
    ColorRGBA8 border;
    float shadow_alpha = 0.0f;
};
SurfaceSpec surface_spec(const ThemeTokens& t, Elevation e);

// 禁用态前景不透明度（0..1）。
inline float disabled_ink_alpha() { return 0.40f; }

// 预设 token（含派生面，任何字段都不会留空）。自定义主题以明暗最近的一档作
// 语义色基准，避免 danger/warning/success 在自定义色下留空。
ThemeTokens preset_tokens(int preset_id);

// 填充派生 token（accent_soft / track_bg / hit_bg / …）。预设与自定义主题统一走
// 此函数，保证「单一强调色 + 细轨」在各主题下的一致性。
void derive_surface_tokens(ThemeTokens& t);
// 目录三级文字栈 + 发丝线（单源；derive_surface_tokens 末尾调用）。
void derive_toc_tiers(ThemeTokens& t);

// ---- 命中底的三块纯计算 ----------------------------------------------------
// 渲染（NavSelection 的正文像素混合）与回归测试共用这一份实现：命中底该是什么
// 颜色、文字像素要不要叠、命中区文字还剩多少对比度，只有一套口径。
// 历史上「测量一套、绘制一套」在本仓库已经出过事故（advance 两套口径），
// 所以这里刻意不把公式复制到测试里。

// 感知明度 0..255（0.299/0.587/0.114，与 tokens_dark 的判暗口径一致）。
float luma(const ColorRGBA8& c);

// WCAG 相对亮度对比度（1..21）。命中区文字必须 ≥ 4.5。
float contrast_ratio(const ColorRGBA8& a, const ColorRGBA8& b);

// 线性混色唯一实现（C26）：在 a→b 之间按 k 逐通道插值，输出继承 a.a。
// 取整模式是差异轴而非实现分叉：Round = +0.5 四舍五入（全仓既有调用点），
// Truncate = 截断（供百分整数域等历史口径在需要时对齐，不许按调用点再写一份）。
enum class MixRounding { Round, Truncate };
ColorRGBA8 mix_rgb(const ColorRGBA8& a, const ColorRGBA8& b, float k,
                   MixRounding rounding = MixRounding::Round);

// 把命中底叠到某个基色上（不透明度取 hit_bg.a）。纯计算，无状态。
ColorRGBA8 blend_hit_over(const ColorRGBA8& base, const ThemeTokens& t);

// 某个像素该叠多厚（0 = 完全不叠，1 = 全叠）：离页面底色越远越不叠，
// 于是文字笔画保持原色，命中区文字对比度不受影响。
float hit_mask_weight(float pixel_luma, float page_luma);

// 预设 ID（持久化到 settings.ini [theme] theme_id）
enum Preset : int {
    LIGHT = 0,
    SEPIA = 1,
    DARK  = 2,
    GREEN = 3,
    CONTRAST = 4,
};

// 一致的主题视图：token 与夜间标志在同一次发布中更新，跨线程读取不会出现
// 「新底色 + 旧夜间标志」的半新半旧状态。
struct ThemeView {
    ThemeTokens tokens;
    bool dark = false;
};

// 当前主题（UI 线程读取；唯一写者是 UI 线程的 apply/apply_custom）。
// worker 线程禁止调用——请用 snapshot()。
const ThemeTokens& current();

// 当前主题 ID（AppSettings.theme_id 的镜像）
int id();

// 跨线程安全快照（原子读取一次即拿到一致视图）。预排版/解码等后台任务在
// 任务开始时取一次，整段任务内使用同一快照。
std::shared_ptr<const ThemeView> snapshot();

// 当前主题是否深色（按正文背景 content_bg 的相对亮度派生）。
// 阶段 E：夜间反色门控的唯一真源，替代已去的持久化 night_mode。
// 线程安全（原子读快照中的夜间标志）。
bool is_dark();

// 应用预设主题：仅刷新 Core token 与当前 id（纯函数，不写 AppSettings）。
// 配置镜像（g_cfg.theme_id/night_mode/background_color）由 App 层 app_theme 回写。
// 返回是否发生切换。
bool apply(int preset_id);

// F7：应用自定义主题 token（custom_theme 派生）。s_id 置 -1 表示当前为自定义。
// 纯函数：不写 AppSettings；镜像由 App 层 app_theme::apply_custom 回写。
bool apply_custom(const ThemeTokens& tokens);

// 菜单名（显示→主题 子菜单文案键）
const char* preset_name_key(int preset_id);

} // namespace theme
