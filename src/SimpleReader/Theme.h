#pragma once

// ============================================================================
// C2 主题系统：token 化颜色（报告 05 设计）。
// 一份定义 → ColorRGBA8（UI 面板色）与 Color4F（正文渲染）双视图。
// 预设：light / sepia / dark / green / contrast；夜间模式（night_mode）保留为
// theme_id 的旧别名（== dark），旧代码路径零改动继续工作。
// ============================================================================

#include "AppSettings.h"   // Color4F / ColorRGBA8（双平台同源）

namespace theme {

// token 清单（详见 docs/analysis/05-ui-ux.md C 节）
// B1：面板视图色收口为可移植 ColorRGBA8（A,R,G,B 序）；消费点在使用处转
// 中性 UI 类型，头文件不依赖任何平台头文件。
struct ThemeTokens {
    ColorRGBA8 window_bg;        // 窗口/面板背景（TocPanel/StatsPanel/FontPanel/查找条）
    ColorRGBA8 text_primary;     // 主文字
    ColorRGBA8 text_secondary;   // 次要文字
    ColorRGBA8 accent;           // 强调色（替代 #eea566）
    ColorRGBA8 border;           // 边框
    ColorRGBA8 hover_bg;         // 悬停行
    ColorRGBA8 selection_bg;     // 选中行（目录）
    ColorRGBA8 scrollbar_track;  // 滚动条底
    ColorRGBA8 scrollbar_dot;    // 章节点
    ColorRGBA8 scrollbar_active; // 当前章节点
    Color4F content_bg;        // 正文背景（可移植渲染色）
};

// 预设 ID（持久化到 settings.ini [theme] theme_id）
enum Preset : int {
    LIGHT = 0,
    SEPIA = 1,
    DARK  = 2,
    GREEN = 3,
    CONTRAST = 4,
};

// UI 度量 token（间距阶 / 字号角色 / 通用几何；DIP，随 DPI 在消费处缩放）。
// 命名对齐 docs/analysis/05-ui-ux.md §C：space xs=4 / s=8 / m=12 / l=16 / xl=24。
struct UiTokens {
    int space_xs = 4;    // 控件内紧凑间距（按钮/图标邻接）
    int space_sm = 8;    // 表单项相邻间距
    int space_md = 12;   // 面板内边距、列表行内缩进
    int space_lg = 16;   // 分组之间间距
    int space_xl = 24;   // 卡片/对话框大留白
    int radius   = 8;    // 卡片/预览圆角
    int font_caption  = 12;  // 次要说明/副标题
    int font_body     = 14;  // 表单正文
    int font_subhead  = 16;  // 小节标题
    int font_title    = 28;  // 主页品牌标题
    int toc_width     = 220; // 目录栏默认宽
    int nav_width     = 16;  // 章节圆点导航条宽
    int list_row_h    = 34;  // 列表/命中行高基准
};

// 当前主题（应用启动与切换时由 apply() 刷新）
const ThemeTokens& current();

// UI 度量 token（与主题色解耦，跨预设恒定；DIP）
const UiTokens& ui();

// 当前主题 ID（AppSettings.theme_id 的镜像）
int id();

// 应用主题：设置 AppSettings::theme_id/night_mode/background_color 并刷新
// 正文与全部面板（触发重绘）。返回是否发生切换。
bool apply(int preset_id);

// 菜单名（显示→主题 子菜单文案键）
const char* preset_name_key(int preset_id);

} // namespace theme
