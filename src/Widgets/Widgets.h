// Widgets.h —— SDL3 原生 UI 层公开接口（窗口 / 事件 / 绘制 / 控件树 / 应用）。
//
// 设计要点（替代原 SdlCompat/wx 兼容层）：
//   * 顶层窗口就是一个 SDL_Window*（SDL_CreateWindow / SDL_GetWindowSurface / SDL_UpdateWindowSurfaceRects）；
//   * 事件就是 SDL_Event（SDL_PollEvent）——处理器直接收 const SDL_Event&，不再包装成 wxEvent；
//   * 绘制落在 SDL_Surface 上（软件光栅 + FreeType 文本）；
//   * 定时器走 SDL_AddTimer / SDL_GetTicks；剪贴板走 SDL_GetClipboardText / SDL_SetClipboardText；
//     文件对话框走 SDL_ShowOpenFileDialog / SDL_ShowSaveFileDialog；显示器信息走 SDL_GetDisplays。
#pragma once

#include "Types.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace widgets {

class Canvas;
class Widget;

// 窗口创建标志（对应 SDL_WindowFlags 的子集）。
enum WidgetFlags : uint32_t {
    kNoFlags = 0,
    kWantChars = 1u << 0,     // 保留字符键（不当作快捷键消费）
    kBorderNone = 1u << 1,
    kPopup = 1u << 2,         // 独立弹层窗口（透明圆角 + 无焦点）
    kTopLevel = 1u << 3,
};

// ---------------------------------------------------------------------------
// 事件封装：指向 SDL 事件本身（零拷贝；直接读 e->type / e->motion.x ...）
// ---------------------------------------------------------------------------
class Event {
public:
    explicit Event(const SDL_Event& ev) : e_(&ev) {}
    const SDL_Event& raw() const { return *e_; }
    const SDL_Event* operator->() const { return e_; }
    Uint32 type() const { return e_->type; }
    // 鼠标/键盘便捷读取
    Point position() const;
    bool left_down() const;
    bool right_down() const;
    bool shift() const { return (SDL_GetModState() & SDL_KMOD_SHIFT) != 0; }
    bool ctrl() const { return (SDL_GetModState() & SDL_KMOD_CTRL) != 0; }
    bool alt() const { return (SDL_GetModState() & SDL_KMOD_ALT) != 0; }

private:
    const SDL_Event* e_;
};

// ---------------------------------------------------------------------------
// 控件（窗口树节点）
// ---------------------------------------------------------------------------
class Widget {
public:
    Widget(Widget* parent, Rect geom = {}, uint32_t flags = kNoFlags);
    virtual ~Widget();

    // 归属
    Widget* parent() const { return parent_; }
    const std::vector<Widget*>& children() const { return children_; }
    Widget* top_level();
    SDL_Window* sdl_window();             // 所在顶层窗口的 SDL_Window*
    const SDL_Window* sdl_window() const;

    // 几何（相对父节点客户区，DIP）
    Rect rect() const { return rect_; }
    void set_rect(Rect r);
    int width() const { return rect_.w; }
    int height() const { return rect_.h; }
    Size client_size() const { return rect_.size(); }
    void set_size(int w, int h) { set_rect(Rect(rect_.x, rect_.y, w, h)); }
    void set_size(Size s) { set_size(s.x, s.y); }
    void set_position(int x, int y) { set_rect(Rect(x, y, rect_.w, rect_.h)); }

    // 显示 / 启用
    virtual bool show(bool visible = true);
    bool visible() const { return visible_; }
    void hide() { show(false); }
    void enable(bool on = true) { enabled_ = on; }
    bool enabled() const { return enabled_; }

    // 焦点 / 捕获
    void set_focus();
    bool has_focus() const;
    static Widget* focus_widget();
    void capture_mouse();
    void release_mouse();
    static Widget* capture_widget();

    // 重绘
    void invalidate(const Rect* r = nullptr);   // 标脏（下一帧重绘）
    void invalidate_now();                      // 立即同步重绘（罕见）

    // 事件钩子：返回 true 表示已消费
    virtual void on_paint(Canvas& c) {}
    // 鼠标坐标已是本控件客户区局部坐标（顶层为其窗口客户区坐标），勿再减 rect()。
    virtual bool on_event(const SDL_Event& e) { (void)e; return false; }
    virtual void on_focus(bool got) { (void)got; }

    // 尺寸变化钩子（布局改了几何时调用；默认空）
    virtual void on_size_changed() {}

    // 改挂到新父窗（追加到末位 = 画在最上层）；raise 只抬高同级次序
    void reparent(Widget* new_parent);
    void raise();

    // 顶层窗口操作（非顶层空实现）
    virtual void set_title(const std::string& utf8);
    virtual void maximize(bool on = true);
    virtual void fullscreen(bool on = true);
    virtual bool is_fullscreen() const;
    virtual void close();

    struct Impl;          // Window.cpp 里的每控件状态（不透明句柄见 impl_）
    void* impl_ = nullptr;

protected:
    void add_child(Widget* c);
    void remove_child(Widget* c);

    Widget* parent_ = nullptr;
    std::vector<Widget*> children_;
    Rect rect_{};
    uint32_t flags_ = 0;
    bool visible_ = true;
    bool enabled_ = true;
    friend class UiRuntime;
};

// ---------------------------------------------------------------------------
// 画布（软件光栅，目标可为 SDL_Surface 或离屏位图）
// ---------------------------------------------------------------------------
// 取证/测试：该字体实际命中的系统族名（UTF-8）。face 为空时按「UI 字体」设置
// （plat::ui_font_candidates）解析，即界面文字真正用的字面。
std::string resolved_family(const Font& f);

class Canvas {
public:
    explicit Canvas(SDL_Surface* target, double scale = 1.0);
    ~Canvas();

    void set_pen(Color c, int width = 1);
    void set_brush(Color c);
    void set_font(const Font& f);
    void set_text_color(Color c);
    void clear(Color c);
    void fill_rect(Rect r);
    void stroke_rect(Rect r);
    void fill_round(Rect r, double radius);
    void stroke_round(Rect r, double radius);
    void line(int x1, int y1, int x2, int y2);
    void circle(int cx, int cy, int r);
    void circle_stroke(int cx, int cy, int r, int width);
    void draw_text(const std::wstring& text, int x, int y);
    void draw_text_rot90(const std::wstring& text, int x, int y);
    void draw_bitmap(const Bitmap& bmp, int x, int y, bool use_mask = false);
    // 位图本身已是物理像素（整帧/条带）：按设备坐标 1:1 落，不再乘界面倍率。
    void draw_bitmap_device(const Bitmap& bmp, int x, int y);
    Size measure_text(const std::wstring& text) const;
    Size measure_ink(const std::wstring& text) const;   // 墨迹包围盒（右端空白不计）
    void set_clip(Rect r);   // save + clip（配套 clear_clip）
    void clear_clip();
    void translate(double dx, double dy);
    void blit_from(Canvas& src, int x, int y, int w, int h, int sx, int sy);
    void present(SDL_Surface* dst);   // 软画布 RGBA → SDL 表面（像素格式自动转换）

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// ---------------------------------------------------------------------------
// 应用：主循环 / 定时器 / 剪贴板 / 对话框 / 显示器 / 工具
// ---------------------------------------------------------------------------
// 把控件所在顶层窗口的当前表面写成 24 位 PNG（测试/取证钩子）。
bool dump_window_png(Widget* w, const std::string& utf8_path);

// 取控件所在顶层窗口当前表面的 RGB24 像素（测试/取证钩子：帧哈希用）。
bool capture_window_rgb(Widget* w, std::vector<unsigned char>& out, int* pw, int* ph);

// 立即同步绘制该控件所在顶层窗口的一帧（不等主循环下一帧）。
// 用于「先画后显」的提示窗/弹窗：窗口出现时表面已是本次内容而不是上一次的旧帧。
void paint_now(Widget* w);

class App {
public:
    static App& instance();
    int run();
    void quit();
    void post(std::function<void()> fn);          // 回投 UI 线程（原 CallAfter）
    void yield();                                  // 泵一轮事件
    bool clipboard_text(std::wstring& out);
    bool set_clipboard_text(const std::wstring& text);
};

// 定时器（SDL_AddTimer 语义 + owner 生命周期绑定）
class Timer {
public:
    explicit Timer(Widget* owner, int id);
    ~Timer();
    void start(int ms, bool one_shot = false);
    void stop();
    bool running() const { return running_; }
    void fire();
    int id() const { return id_; }
    std::function<void(int)> on_tick;

private:
    Widget* owner_ = nullptr;
    int id_ = 0;
    SDL_TimerID tid_ = 0;
    bool running_ = false;
    bool one_shot_ = false;
    friend struct TimerBridge;
};

}  // namespace widgets
