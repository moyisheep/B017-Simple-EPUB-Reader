#pragma once

// ============================================================
// HtmlPanel.height —— 独立可复用 HTML 展示面板的「无头核心」
// 方案见 docs/html-window-architecture-analysis-2026-12-03.md §6 路径 C。
//
// 分层（关键设计）：
//   * 本文件只含纯 C++ 核心（零 wx 依赖），可以被无头测试直接链接；
//   * wxPanel 外壳在 HtmlPanelWx.height/.cpp（仅 app_wx 源集，负责落屏/滚轮/滚动条）。
// 这样「展示页可无头取证」与「组件本身是 wxPanel」两个要求同时成立，
// 且测试目标无需引入 wx/显示环境。
//
// 渲染链复用既有设施（不新建引擎）：
//   litehtml 排版 → render::IMetrics / render::IRenderTarget（SkiaBackend）
//   → RGBA8 读回 →（wx 外壳经 host_image::rgba_to_wx_image → DrawBitmap）
//
// 容器适配仅依赖 render::IMetrics / render::IRenderTarget 抽象接口，
// 不模板化到具体后端类型（规避 HeadlessRenderer.cpp:20 HeadlessDocContainerT
// 对 get_image/save_png 等具体类型面的硬耦合教训）。
// ============================================================

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace htmlpanel {

// 主题 CSS 自定义属性（HTML 模板以 var(--sr-bg) 等形式引用）。
// 与 theme::ThemeTokens 的解耦映射：app 侧由 theme_vars_from_current() 生成，
// 无头侧可直接构造，用于主题注入像素变化断言。
struct ThemeVars {
    std::string bg;      // 面板背景
    std::string text;    // 主文字
    std::string text2;   // 次要文字
    std::string accent;  // 强调色
    std::string border;  // 边框
    std::string card;    // 卡片背景
    std::string inset;   // 下陷区背景
    std::string accent_soft;  // 选中淡底（派生）
    std::string track_bg;     // 进度轨/未选中指示（派生）
    std::string hover;        // 悬停行底色
};

// ColorRGBA8 语义为 (A,R,G,B)；输出 litehtml 可解析的 #RRGGBBAA。
std::string hex8_rgba(std::uint8_t a, std::uint8_t r, std::uint8_t g, std::uint8_t b);
// Color4F 语义为 (r,g,b,a∈0..1)；输出 #RRGGBBAA。
std::string hex4f(float r, float g, float b, float a);

// 生成 :root{--sr-bg:...;--sr-text:...;...} 片段（作为 litehtml user_styles 注入）。
std::string theme_css(const ThemeVars& v);

// HTML 文本转义（& < > " '）——模板数据绑定统一走此函数，防注入。
std::string escape_html(const std::string& s);

// 解码位图帧：容器图像回调的返回类型，与 SkiaDecodedImage 解耦。
// rgba 为 straight RGBA8，stride = width*4。
struct DecodedImage {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba;
};
using ImageProvider = std::function<DecodedImage(const std::string& url)>;

// ------------------------------------------------------------
// HtmlDocumentView —— 无头渲染核心
// 生命周期：构造时创建 metrics/target/container；set_html 时重建 document；
//           每次 set_theme_variables / set_viewport 重排 + 重绘一帧（一次性渲染）。
// ------------------------------------------------------------
class HtmlDocumentView final {
public:
    using LinkClickHandler = std::function<void(const std::string& href)>;
    // 表单控件（checkbox/radio）值变化回调：id 为元素 id，checked 为选中态。
    // 文本控件编辑态（text/number）不在此列（后续阶段）。
    using FormChangeHandler = std::function<void(const std::string& id, bool checked)>;
    // 文本控件值变化回调：id + 当前文本（仅在值真正变化时回调，光标移动不触发）。
    using TextInputHandler = std::function<void(const std::string& id, const std::string& text)>;

    explicit HtmlDocumentView(int width_px, int height_px);
    ~HtmlDocumentView();
    HtmlDocumentView(const HtmlDocumentView&) = delete;
    HtmlDocumentView& operator=(const HtmlDocumentView&) = delete;

    // 设置 HTML（UTF-8）与附加 CSS；排版 + 光栅一帧。空 HTML 返回 false。
    // 最终注入的 user_styles = theme_css(vars_) + "\n" + base_css。
    bool set_html(const std::string& html_utf8, const std::string& base_css = {});
    // 主题变量变化：用当前 HTML/CSS 重建文档并重绘（不要求重新 set_html）。
    bool set_theme_variables(const ThemeVars& v);
    // 仅记录主题变量（不重建文档）；下次 set_html 时生效。
    // 用于「新页面 + 新主题」一次重建，避免先换主题再换页面的两次全量重建。
    void set_theme_vars(const ThemeVars& v);
    // 视口尺寸变化：更新容器 viewport/media，重排 + 重绘。
    bool set_viewport(int width_px, int height_px);

    int  viewport_width() const;
    int  viewport_height() const;
    int  content_height() const;   // 排版总高（像素），用于滚动范围
    bool has_document() const;

    const std::string& html() const;
    const std::string& base_css() const;
    const std::string& last_hit_href() const;

    // 离屏帧：RGBA8 straight，长度 = viewport_width()*viewport_height()*4。
    // 首次调用同步 Skia 缓冲（惰性），后续帧未变直接返回缓存。
    const std::vector<std::uint8_t>& rgba() const;
    // PNG 导出（无头取证/黄金样本；UTF-8 窄路径）。
    bool save_png(const std::string& utf8_path) const;

    // 命中测试：入参为视口坐标，内部叠加 scroll_y 映射到文档坐标，
    // 经 litehtml document::on_lbutton_down/up 派发锚点点击 →
    // 容器 on_anchor_click → set_link_click_handler 注册的回调。
    // 命中锚点返回 true；同时记录 last_hit_href() 供无头断言。
    bool hit_test(int x, int y);
    // 按 href 精确命中锚点并派发一次点击（测试/取证用；走与鼠标相同的命中链路）。
    bool click_href(const std::string& href);
    // 鼠标悬停：派发 litehtml on_mouse_over，切换 :hover 伪类。
    // 返回 true 表示样式发生变化——此时核心已重绘当前帧，调用方需重建位图。
    bool mouse_over(int x, int y);
    // 鼠标移出：清除 :hover 伪类。返回 true 表示样式发生变化（同上）。
    bool mouse_leave();
    void set_link_click_handler(LinkClickHandler handler);
    void set_form_change_handler(FormChangeHandler handler);
    void set_text_change_handler(TextInputHandler handler);
    void set_image_provider(ImageProvider provider);

    // ---- 焦点与键盘编辑（设置页文本控件；wx 壳映射按键事件到这些语义操作）----
    // 焦点在可聚焦元素间前后移动（含 :focus-visible）。返回 true 表示帧已更新。
    bool focus_next();
    bool focus_prev();
    // 当前焦点是否为文本控件（text/number/password/search/textarea）。
    bool has_text_focus() const;
    // 在光标处插入 UTF-8 文本（有选区时先替换选区）。返回 true 表示帧已更新。
    bool insert_text(const std::string& utf8);
    bool backspace();
    bool delete_forward();
    // 方向键：direction<0 左移一个 UTF-8 字符，>0 右移；extend=true 为 Shift 扩选。
    bool move_caret(int direction, bool extend_selection);
    // Home/End（to_end=true 为行尾）。extend 同上。
    bool move_caret_edge(bool to_end, bool extend_selection);
    bool select_all();
    // 删除当前选区（粘贴/剪切/删除共用；无选区返回 false）。
    bool delete_selection();
    // 取当前选区文本（无文本焦点/无选区返回 false）。
    bool selected_text(std::string& out) const;

    // ---- 只读页的鼠标选区（浮层内可选中、可复制）----
    // 与文本控件选区（上面那组）互不干扰：这里选的是正文绘制串。
    // 需要鼠标拖选的面板调用 set_text_selectable(true) 开启；默认关闭。
    void set_text_selectable(bool on);
    bool text_selectable() const;
    // 开始/延伸鼠标选区（视口坐标）。未开选择或文档无文本时返回 false。
    bool selection_begin(int x, int y);
    bool selection_extend(int x, int y);
    void selection_clear();
    // 全选正文文本；返回 true 表示选区已更新（帧已重绘）。
    bool select_all_text();
    // 当前正文选区文本（多行以换行符连接）；无选区返回 false。
    bool selection_text(std::string& out) const;
    bool has_selection() const;

    // ---- 原生编辑控件桥接（wx 壳把焦点交给 wxTextCtrl 承接 IME/输入法）----
    // 焦点文本控件的完整状态：UTF-8 文本 + 字节偏移的 caret/选区。
    bool focused_text_state(std::string& text, int& caret, int& sel_start, int& sel_end) const;
    // 用完整状态写回焦点文本控件（值变化时才触发 text_change 回调）。
    bool set_focused_text_state(const std::string& text, int caret, int sel_start, int sel_end);
    // 焦点文本控件在视口中的矩形（供原生控件叠放）；无文本焦点返回 false。
    bool focused_text_rect(int& x, int& y, int& w, int& h) const;

    // 滚动（视口像素）；内部 clamp 到 [0, content_height()-viewport_height()]。
    void set_scroll_y(int y);
    // 只把滚动位置归零，不重绘（供换页时在 set_html 前静默重置，避免多渲染一帧）。
    void reset_scroll();
    int  scroll_y() const;
    int  max_scroll_y() const;

    // ---- 文档内滚动容器（overflow-y:auto 元素；长列表页的“导航固定 + 内容滚动”）----
    // 滚轮路由：把 (x,y)（视口坐标）处的 dy 交给 litehtml 内部滚动容器。
    // 返回实际消费的像素（0 表示此处无内滚动容器或已到边界，调用方可回退外层滚动）。
    int  scroll_content(int x, int y, int dy);
    // 读取 (x,y) 所指内滚动容器的状态（pos/max 单位像素，box 为其视口矩形）。
    // 内部用「滚到底/滚到顶再还原」探测（litehtml 不暴露 scroll_view 状态），
    // 不产生净变化、不重绘。此处没有可滚动容器时返回 false。
    bool content_scroll_state(int x, int y, int& pos, int& max,
                              int& box_y, int& box_h) const;
    // 把 (x,y) 所指内滚动容器滚到绝对位置（自动 clamp；帧有变化时已重绘）。
    bool set_content_scroll(int x, int y, int target);

private:
    struct Impl;
    // 按当前 HTML/主题/滚动位置重绘一帧到离屏目标（:hover 等状态变化后复用）。
    bool render_frame();
    // 选区几何：最近的绘制串 / 串内字节偏移 / 归一化区间 / 高亮绘制。
    int  run_at(int x, int y) const;
    std::size_t byte_at(int run_index, int x) const;
    void selection_span(int& first_run, std::size_t& first_byte,
                        int& last_run, std::size_t& last_byte) const;
    void draw_selection_highlight();
    std::unique_ptr<Impl> impl_;
    ThemeVars vars_;
    std::string html_;
    std::string base_css_;
    std::string last_href_;
};

} // namespace htmlpanel
