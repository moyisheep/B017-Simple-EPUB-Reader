// C1：从 HostContract.cpp 机械搬迁的测试钩子模块（纯搬迁，行为不变）。
#include "HostInternal.h"
#include "TestHooksSupport.h"   // SIMP-34：区段 TU 的入口声明
#include "KeyMap.h"   // SIMP-34：键位表取证钩子按同一张表解析
#include "FlowPlan.h"
#include "HostImageUtil.h"
#include "Draw.h"          // draw::ToU8（IME 钩子回写文本值）
#include "../Book/TextUtil.h"
#include <atomic>   // 状态 dump 的采样序号（只增，让读端能判断是否读到旧文件）
#include "../Platform/Platform.h"   // plat::ui_scale_factor：子窗口采帧按设备像素分配位图
#include "FootnotePopup.h"
#include "ImageViewer.h"   // 插图查看器钩子：合成帧落 PNG / 状态取证
#include "AppTheme.h"
#include "GotoCommands.h"   // Ctrl+G 跳转条：真实输入/回车路径 + 状态断言
#include "SettingsWindow.h"
#include "StatsWindow.h"
#include "MenuBar.h"
#include "../Engine/FootnoteNotes.h"
#include "../Render/SdlBackend.h"   // render::run_text_bench：文本单价分解探针
#include "../Render/SdlFont.h"      // take_glyph_raster_stats：首绘长帧的栅格化分段
#include "PrelayoutTypes.h"        // g_prelaidRequested：在途预排版请求数（首绘归因）
#include "DiagChannel.h"    // SIMP-31：命名空间化诊断通道（与文件钩子并行）
#include "DiagCommands.h"
#include "../Widgets/Widgets.h"

#include <array>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <sstream>
#include <functional>
#include <thread>

#if defined(SR_ENABLE_TEST_HOOKS) && SR_ENABLE_TEST_HOOKS

// MenuBar.cpp 提供：当前弹层链根/最深层窗口（MSW wxPopupWindow 不进
// wxTopLevelWindows，测试钩子无法枚举，只能直取）。
widgets::Widget* uimenu_test_popup(bool deepest);


namespace {

widgets::Point window_client_point(widgets::Widget* t, int x, int y)
{
    for (widgets::Widget* q = t; q && q->parent(); q = q->parent()) {
        x += q->rect().x;
        y += q->rect().y;
    }
    return {x, y};
}

void post_mouse(widgets::Widget* target, Uint32 type, int x, int y, int clicks = 1)
{
    if (!target) return;
    SDL_Window* win = target->sdl_window();
    if (!win) return;
    const widgets::Point wc = window_client_point(target, x, y);
    SDL_Event ev{};
    ev.type = type;
    if (type == SDL_EVENT_MOUSE_MOTION) {
        ev.motion.windowID = SDL_GetWindowID(win);
        ev.motion.x = static_cast<float>(wc.x);
        ev.motion.y = static_cast<float>(wc.y);
    } else {
        ev.button.windowID = SDL_GetWindowID(win);
        ev.button.button = SDL_BUTTON_LEFT;
        ev.button.down = (type == SDL_EVENT_MOUSE_BUTTON_DOWN);
        ev.button.clicks = static_cast<Uint8>(clicks);
        ev.button.x = static_cast<float>(wc.x);
        ev.button.y = static_cast<float>(wc.y);
    }
    SDL_PushEvent(&ev);
    widgets::App::instance().yield();
}

void post_click(widgets::Widget* target, int x, int y)
{
    post_mouse(target, SDL_EVENT_MOUSE_MOTION, x, y);
    post_mouse(target, SDL_EVENT_MOUSE_BUTTON_DOWN, x, y);
    post_mouse(target, SDL_EVENT_MOUSE_BUTTON_UP, x, y);
}

void post_dclick(widgets::Widget* target, int x, int y)
{
    post_mouse(target, SDL_EVENT_MOUSE_MOTION, x, y);
    post_mouse(target, SDL_EVENT_MOUSE_BUTTON_DOWN, x, y, 1);
    post_mouse(target, SDL_EVENT_MOUSE_BUTTON_UP, x, y, 1);
    post_mouse(target, SDL_EVENT_MOUSE_BUTTON_DOWN, x, y, 2);
    post_mouse(target, SDL_EVENT_MOUSE_BUTTON_UP, x, y, 2);
}

void post_key(widgets::Widget* target, SDL_Keycode key)
{
    if (!target) return;
    SDL_Event ev{};
    ev.type = SDL_EVENT_KEY_DOWN;
    ev.key.key = key;
    SDL_PushEvent(&ev);
    widgets::App::instance().yield();
}

} // namespace

namespace testhooks {

void send_mouse(widgets::Widget* t, Uint32 type, int x, int y, bool leftDown, int clicks)
{
    if (!t) return;
    SDL_Event ev{};
    ev.type = type;
    const widgets::Point wc = window_client_point(t, x, y);
    if (type == SDL_EVENT_MOUSE_MOTION) {
        ev.motion.windowID = SDL_GetWindowID(t->sdl_window());
        ev.motion.x = static_cast<float>(wc.x);
        ev.motion.y = static_cast<float>(wc.y);
        ev.motion.state = leftDown ? SDL_BUTTON_LMASK : 0;
    } else {
        ev.button.windowID = SDL_GetWindowID(t->sdl_window());
        ev.button.button = SDL_BUTTON_LEFT;
        ev.button.down = (type == SDL_EVENT_MOUSE_BUTTON_DOWN);
        ev.button.clicks = static_cast<Uint8>(clicks);
        ev.button.x = static_cast<float>(wc.x);
        ev.button.y = static_cast<float>(wc.y);
    }
    SDL_PushEvent(&ev);
    widgets::App::instance().yield();
}

void send_key(widgets::Widget* t, SDL_Keycode key, unsigned mods)
{
    if (!t) return;
    SDL_Event ev{};
    ev.type = SDL_EVENT_KEY_DOWN;
    ev.key.key = key;
    ev.key.mod = mods;
    SDL_PushEvent(&ev);
    widgets::App::instance().yield();
}

} // namespace testhooks

namespace ui_portable {

// 采帧文件名白名单：仅允许纯文件名（字母数字 . _ -），禁止路径分隔符与 ..
bool normalize_shot_name(std::string& name) {
    while (!name.empty() && (name.back() == '\r' || name.back() == '\n')) name.pop_back();
    if (name.empty() || name.size() > 128) return false;
    if (name == "." || name == "..") return false;
    if (name.find("..") != std::string::npos) return false;
    for (unsigned char c : name) {
        if (!(std::isalnum(c) || c == '.' || c == '_' || c == '-')) return false;
    }
    return true;
}
// 落盘目录：PNG 通道写 <settings 父目录>/shots/<名>。历史实现从不建目录，而目录缺失时
// wxImage::SaveFile / target->save_png 一律静默返回 false，现象是"钩子没反应"却查不出原因。
// 这里显式建目录并把失败原因交回调用方（落进 *_result.txt 的 err=）。
bool ensure_shot_dir(const std::string& out, std::string& why) {
    const std::string parent = fs_parent_u8(out);
    if (parent.empty()) {
        why = "no-parent";
        return false;
    }
    std::error_code ec;
    const std::filesystem::path dirPath = plat::fs_path_from_utf8(parent);
    std::filesystem::create_directories(dirPath, ec);
    if (!std::filesystem::is_directory(dirPath)) {
        why = "mkdir-failed:" + (ec ? ec.message() : std::string("not-a-dir"));
        return false;
    }
    return true;
}

// 落盘校验：0 字节（写成功但内容是空）同样算失败，避免"文件在、图是空的"被当成通过。
bool shot_written(const std::string& out, std::string& why) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(plat::fs_path_from_utf8(out), ec);
    if (ec) {
        why = "size-failed:" + ec.message();
        return false;
    }
    if (size == 0) {
        why = "zero-bytes";
        return false;
    }
    return true;
}
// 进程起点：静态初始化早于 wxApp 创建，用于「冷启动 → 首帧」的分母。
static const std::chrono::steady_clock::time_point kProcStart = std::chrono::steady_clock::now();

// Phase 2 分段计时转储：<段>_ms=累计毫秒 <段>_n=调用次数（L 排版 / D 解码 / B 烘焙 / C 拷贝）。
void seg_dump(std::ostream& os, const char* name, const SegStat& s) {
    os << " " << name << "_ms="
       << (static_cast<double>(s.us.load(std::memory_order_relaxed)) / 1000.0)
       << " " << name << "_n=" << s.n.load(std::memory_order_relaxed);
}
void seg_dump_all(std::ostream& os) {
    seg_dump(os, "segL", g_segLayout);
    seg_dump(os, "segD", g_segDecode);
    seg_dump(os, "segB", g_segBake);
    seg_dump(os, "segBd", g_segBakeDraw);
    seg_dump(os, "segBc", g_segBakeConv);
    seg_dump(os, "segC", g_segCopy);
    os << " frames=" << g_paintFrames.load(std::memory_order_relaxed);
}

// 查找浮层取证：父面板自绘 + 命中列表子窗分别画到离屏表面后合成 PNG。
bool capture_find_bar_png(const std::string& out)
{
    if (!g_host.findBar || out.empty()) return false;
    for (int i = 0; i < 3; ++i) {
        g_host.findBar->invalidate();
        g_host.findBar->invalidate_now();
        widgets::App::instance().yield();
        SDL_Delay(30);
    }
    const widgets::Size sz = g_host.findBar->client_size();
    if (sz.x <= 0 || sz.y <= 0) return false;
    const double scale = std::max(0.01, plat::ui_scale_factor());
    const int pw = static_cast<int>(std::ceil(sz.x * scale));
    const int ph = static_cast<int>(std::ceil(sz.y * scale));
    SDL_Surface* surf = SDL_CreateSurface(pw, ph, SDL_PIXELFORMAT_RGBA32);
    if (!surf) return false;
    widgets::Canvas c(surf, scale);
    c.clear(SDL_Color{0, 0, 0, 255});
    g_host.findBar->on_paint(c);
    if (g_host.findHits && g_host.findHits->visible()) {
        const widgets::Size ls = g_host.findHits->client_size();
        if (ls.x > 0 && ls.y > 0) {
            const widgets::Rect pos = g_host.findHits->rect();
            c.translate(pos.x, pos.y);
            g_host.findHits->on_paint(c);
            c.translate(-pos.x, -pos.y);
        }
    }
    c.present(surf);

    {
        int bx0 = pw, by0 = ph, bx1 = -1, by1 = -1;
        std::vector<unsigned char> rgb(static_cast<size_t>(pw) * static_cast<size_t>(ph) * 3);
        SDL_ConvertPixels(pw, ph, surf->format, surf->pixels, surf->pitch,
                          SDL_PIXELFORMAT_RGB24, rgb.data(), pw * 3);
        const unsigned char* data = rgb.data();
        for (int y = 0; y < ph; ++y) {
            for (int x = 0; x < pw; ++x) {
                const int o = (y * pw + x) * 3;
                if (data[o] < 200 || data[o + 1] < 200 || data[o + 2] < 200) {
                    if (x < bx0) bx0 = x;
                    if (y < by0) by0 = y;
                    if (x > bx1) bx1 = x;
                    if (y > by1) by1 = y;
                }
            }
        }
        std::fprintf(stderr, "[findcap] dip=%dx%d scale=%.3f bitmap=%dx%d ink=[%d,%d..%d,%d]\n",
                     sz.x, sz.y, scale, pw, ph, bx0, by0, bx1, by1);
        std::fflush(stderr);
    }
    widgets::Image img(pw, ph);
    bool ok = img.ok() && SDL_ConvertPixels(pw, ph, surf->format, surf->pixels, surf->pitch,
                                           SDL_PIXELFORMAT_RGB24, img.data(), pw * 3);
    SDL_DestroySurface(surf);
    if (ok) ok = img.save_png(out);
    return ok;
}

// ---- moved from wx_portable_host.cpp line 5766 ----
static void poll_test_hooks_body();

namespace {
// 诊断通道的一次性启动：注册命令 → 启动断言（重名直接 abort）→ 起命名管道。
// 通道与文件钩子的两个开关相互独立：
//   * 构建期 SIMPLEADER_ENABLE_TEST_HOOKS=OFF → 本文件这一段整体不存在（无入口、无字符串）；
//   * 构建期 ON + 运行期 SR_ENABLE_TEST_HOOKS 未置 1 → 通道照样起，但每条命令都回
//     「运行期开关没开」的可读错误，而不是像文件钩子那样静默什么都不发生。
void diag_bootstrap()
{
    static bool done = false;
    if (done) return;
    done = true;
    diag::register_app_commands();
    // 自检口：故意重复注册一条已存在的命令，用来验证「重名在启动时断言失败」。
    if (const char* dup = std::getenv("SR_DIAG_DUP_SELFTEST")) {
        if (*dup && std::string(dup) != "0") {
            diag::registry().add("state.dump",
                                 [](const std::vector<std::string>&) {
                                     return diag::Reply::success("duplicate");
                                 },
                                 __FILE__ ":" DIAG_STRINGIFY(__LINE__));
        }
    }
    diag::registry().finalize("应用启动", settings_dir().c_str());
    const char* v = std::getenv("SR_ENABLE_TEST_HOOKS");
    const bool runtime = v && *v && std::string(v) != "0";
    if (!runtime) {
        diag::channel().set_gate(
            "诊断通道已编译进本二进制，但运行期开关 SR_ENABLE_TEST_HOOKS 未置 1："
            "设置该环境变量后重启进程");
    }
    const std::string pipe = diag::channel().start(diag::Channel::default_name());
    if (pipe.empty()) {
        std::fprintf(stderr, "[diag] 通道启动失败：命名管道未就绪\n");
    } else {
        std::fprintf(stderr, "[diag] 通道就绪 %s 命令数=%d%s\n", pipe.c_str(),
                     static_cast<int>(diag::registry().names().size()),
                     runtime ? "" : "（运行期开关关闭，命令一律回错误）");
    }
    std::fflush(stderr);
}
} // namespace

void poll_test_hooks()
{
    // 需显式环境变量开启，避免发布版进程被本机任意脚本经钩子文件驱动。
    static const bool enabled = [] {
        const char* v = std::getenv("SR_ENABLE_TEST_HOOKS");
        return v && *v && std::string(v) != "0";
    }();
    // 防重入：采帧钩子在 Yield 内会让定时器再次派发，嵌套执行会打乱被测状态
    // （另一个钩子文件被提前消费、状态文件与位图取自不同帧）。
    static bool in_poll = false;
    if (in_poll) return;
    in_poll = true;
    struct Reset { bool* p; ~Reset() { *p = false; } } reset{&in_poll};
    // 通道先于开关判断执行：运行期开关关闭时它要能回可读错误（见 diag_bootstrap）。
    diag_bootstrap();
    diag::channel().pump(diag::registry());
    if (!enabled) return;
    poll_test_hooks_body();
}


// ------------------------------------------------------------
// 脚注就地预览验收脚本（sr_test_footnote.txt）
//
// 一行一个命令，每 tick（500ms）执行一步，结果逐行追加到
// sr_test_footnote_log.txt（每行 flush，脚本被强杀也不丢证据）：
//   open <path>                 打开书籍
//   wait <ticks>                等待 N 个 tick
//   click <needle>              点击 href 含 needle 的锚点（真实鼠标事件链）
//   classify <needle>           只调 footnote::classify，不点击（误判测试取证）
//   wheel <dy>                  滚轮（物理 px，正=向下），与真机同一出口
//   state <label>               记录 scroll / docH / popup / focus / 选中长度
//   selectall <label>           浮层全选 + 取文本
//   drag x1 y1 x2 y2 <label>    浮层内拖选 + 取文本
//   esc <label>                 向当前焦点窗口派发 Esc
//   outside x y <label>         在画布 (x,y) 派发点击（浮层外点击）
//   jump <label>                点「跳转到注释原文」
//   popup_png <name>            浮层内容 PNG 落 shots/
//   canvas_png <name>           正文画布 PNG 落 shots/
// ------------------------------------------------------------
struct FootnoteScript {
    bool                     active = false;
    bool                     finished = false;
    std::vector<std::string> lines;
    std::size_t              index = 0;
    int                      wait_ticks = 0;
    std::string              dir;
};

FootnoteScript g_footnote_script;

litehtml::element::ptr footnote_find_anchor(litehtml::document* doc, const std::string& needle) {
    if (!doc || needle.empty()) return nullptr;
    litehtml::element::ptr hit;
    std::function<void(const litehtml::element::ptr&)> find =
        [&](const litehtml::element::ptr& el) {
            if (!el || hit) return;
            const char* href = el->get_attr("href");
            if (href && std::string(href).find(needle) != std::string::npos) { hit = el; return; }
            for (const auto& child : el->children()) find(child);
        };
    find(doc->root());
    return hit;
}

bool footnote_click_anchor(const litehtml::element::ptr& hit, int* out_x = nullptr,
                          int* out_y = nullptr) {
    if (!hit || !g_host.canvas) return false;
    litehtml::element::ptr clickable = hit;
    if (clickable->get_placement().width.value() <= 0 ||
        clickable->get_placement().height.value() <= 0) {
        std::function<litehtml::element::ptr(const litehtml::element::ptr&)> pick =
            [&](const litehtml::element::ptr& el) -> litehtml::element::ptr {
                if (!el) return nullptr;
                const auto& r = el->get_placement();
                if (r.width.value() > 0 && r.height.value() > 0) return el;
                for (const auto& child : el->children())
                    if (auto p = pick(child)) return p;
                return nullptr;
            };
        for (const auto& child : clickable->children())
            if (auto p = pick(child)) { clickable = p; break; }
    }
    const litehtml::position pos = clickable->get_placement();
    const sel::ViewMapping vm = current_view_mapping();
    const sel::Point cp = sel::doc_to_client(pos.x + pos.width / 2,
                                             pos.y + pos.height / 2, vm);
    const widgets::Point at(static_cast<int>(cp.x), static_cast<int>(cp.y));
    if (out_x) *out_x = at.x;
    if (out_y) *out_y = at.y;
    post_click(g_host.canvas, at.x, at.y);
    return true;
}

void footnote_log(std::ostream& os, const std::string& label, const char* extra = nullptr) {
    os << label;
    if (g_host.active) {
        os << " scroll=" << static_cast<double>(g_host.active->scroll_y)
           << " docH=" << static_cast<double>(g_host.active->doc_h)
           << " spine=" << g_host.active->cur_spine;
    }
    os << " popup=" << (footnoteui::visible() ? 1 : 0)
       << " popupFocus=" << (footnoteui::popup_has_focus() ? 1 : 0);
    int pw = 0, ph = 0, px = 0, py = 0;
    const bool has_popup = footnoteui::popup_metrics(pw, ph, px, py);
    if (has_popup) os << " popupRect=" << px << "," << py << "," << pw << "," << ph;
    if (g_host.canvas) {
        const widgets::Point origin(g_host.canvas->rect().x, g_host.canvas->rect().y);
        os << " canvasOrig=" << origin.x << "," << origin.y;
        if (has_popup) {
            // 合成截图用：浮层相对画布左上的 DIP 偏移（画布 PNG 按 DIP 分配）。
            const double scale = std::max(0.01, plat::ui_scale_factor());
            os << " popupInCanvas=" << static_cast<int>((px - origin.x) / scale)
               << "," << static_cast<int>((py - origin.y) / scale);
        }
    }
    widgets::Widget* focus = widgets::Widget::focus_widget();
    os << " focus=" << (focus == g_host.canvas ? "canvas" : (focus ? "other" : "none"));
    if (extra) os << " " << extra;
    os << "\n";
    os.flush();
}

std::string footnote_short(const std::string& text, std::size_t limit = 60) {
    std::string out = text.substr(0, std::min(limit, text.size()));
    for (char& c : out) if (c == '\n' || c == '\r') c = ' ';
    return out;
}

void footnote_script_step(const std::string& dir) {
    FootnoteScript& sc = g_footnote_script;
    std::error_code ec;
    if (!sc.active) {
        if (sc.finished) return;
        if (!std::filesystem::exists(dir + "sr_test_footnote.txt")) return;
        std::ifstream f(dir + "sr_test_footnote.txt");
        std::string line;
        while (std::getline(f, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
            if (!line.empty() && line[0] != '#') sc.lines.push_back(line);
        }
        f.close();
        std::filesystem::remove(dir + "sr_test_footnote.txt", ec);
        sc.active = true;
        sc.index = 0;
        sc.dir = dir;
        std::ofstream os(dir + "sr_test_footnote_log.txt", std::ios::trunc);
        os << "script=" << sc.lines.size() << " steps\n";
        os.flush();
        return;
    }
    if (sc.wait_ticks > 0) { --sc.wait_ticks; return; }

    std::ofstream os(sc.dir + "sr_test_footnote_log.txt", std::ios::app);
    if (sc.index >= sc.lines.size()) {
        sc.active = false;
        sc.finished = true;
        os << "done=1\n";
        os.flush();
        return;
    }
    const std::string line = sc.lines[sc.index++];
    std::istringstream iss(line);
    std::string cmd;
    iss >> cmd;
    if (cmd == "wait") {
        int ticks = 1;
        iss >> ticks;
        sc.wait_ticks = std::max(1, ticks);
        return;
    }
    if (cmd == "open") {
        std::string path;
        std::getline(iss, path);
        while (!path.empty() && path.front() == ' ') path.erase(path.begin());
        open_book(path);
        os << "open path=" << path << "\n";
        os.flush();
        return;
    }
    if (cmd == "click") {
        std::string needle;
        iss >> needle;
        const auto hit = footnote_find_anchor(g_host.active ? g_host.active->doc.get() : nullptr, needle);
        const std::string href = hit && hit->get_attr("href") ? hit->get_attr("href") : "";
        const footnote::Decision d = footnote::classify(
            g_host.active ? g_host.active->doc.get() : nullptr, hit, href);
        int cx = -1, cy = -1;
        const bool ok = footnote_click_anchor(hit, &cx, &cy);
        footnote_log(os, "click " + needle + (ok ? " ok" : " miss"),
                     ("at=" + std::to_string(cx) + "," + std::to_string(cy) +
                      " handled=" + std::to_string(d.handled ? 1 : 0)).c_str());
        return;
    }
    if (cmd == "classify") {
        std::string needle;
        iss >> needle;
        const auto hit = footnote_find_anchor(g_host.active ? g_host.active->doc.get() : nullptr, needle);
        const std::string href = hit && hit->get_attr("href") ? hit->get_attr("href") : "";
        const footnote::Decision d = footnote::classify(
            g_host.active ? g_host.active->doc.get() : nullptr, hit, href);
        os << "classify " << needle << " found=" << (hit ? 1 : 0)
           << " handled=" << (d.handled ? 1 : 0) << " target=" << d.target_id << "\n";
        os.flush();
        return;
    }
    if (cmd == "wheel") {
        int dy = 0;
        iss >> dy;
        wheel_step(dy);
        os << "wheel dy=" << dy << "\n";
        os.flush();
        return;
    }
    if (cmd == "state") {
        std::string label;
        iss >> label;
        footnote_log(os, "state " + label);
        return;
    }
    if (cmd == "selectall") {
        std::string label, text;
        iss >> label;
        const bool ok = footnoteui::popup_select_all(text);
        footnote_log(os, "selectall " + label + (ok ? " ok" : " miss"),
                     ("len=" + std::to_string(text.size()) + " text=\"" + footnote_short(text) + "\"").c_str());
        return;
    }
    if (cmd == "drag") {
        int x1 = 0, y1 = 0, x2 = 0, y2 = 0;
        std::string label;
        iss >> x1 >> y1 >> x2 >> y2 >> label;
        std::string text;
        const bool ok = footnoteui::popup_drag_select(x1, y1, x2, y2, text);
        footnote_log(os, "drag " + label + (ok ? " ok" : " miss"),
                     ("len=" + std::to_string(text.size()) + " text=\"" + footnote_short(text) + "\"").c_str());
        return;
    }
    if (cmd == "esc") {
        std::string label;
        iss >> label;
        widgets::Widget* focus = widgets::Widget::focus_widget();
        bool sent = false;
        if (focus) {
            post_key(focus, SDLK_ESCAPE);
            sent = true;
        }
        footnote_log(os, "esc " + label + (sent ? " sent" : " nobody"));
        return;
    }
    if (cmd == "outside") {
        int x = 0, y = 0;
        std::string label;
        iss >> x >> y >> label;
        bool sent = false;
        if (g_host.canvas) {
            post_click(g_host.canvas, x, y);
            sent = true;
        }
        footnote_log(os, "outside " + label + (sent ? " ok" : " miss"));
        return;
    }
    if (cmd == "jump") {
        std::string label;
        iss >> label;
        const bool ok = footnoteui::popup_jump();
        footnote_log(os, "jump " + label + (ok ? " ok" : " miss"));
        return;
    }
    if (cmd == "popup_png" || cmd == "canvas_png") {
        std::string name;
        iss >> name;
        std::string d = dir;
        while (!d.empty() && (d.back() == '/' || d.back() == '\\')) d.pop_back();
        const std::string out = fs_parent_u8(d) + "/shots/" + name;
        bool ok = false;
        if (cmd == "popup_png") ok = footnoteui::popup_png(out);
        else if (g_host.active && g_host.active->target) ok = g_host.active->target->save_png(out);
        os << cmd << " " << name << (ok ? " ok" : " miss") << "\n";
        os.flush();
        return;
    }
    os << "unknown=" << line << "\n";
    os.flush();
}

// ---- 插图查看器脚本钩子（sr_test_imgview.txt -> sr_test_imgview_log.txt）----
// 与脚注脚本同一套写法：逐行一条命令，每步落一行 ASCII 状态，供无头断言。
// 命令：wait N | open <needle|synth:WxH> | mode fit|actual|double | mode_at <档> x y |
//       pan dx dy | key esc|plus|minus|left|right|up|down | click_view x y |
//       click x y（画布真实事件，走图片命中链路）| state | png <name> | close
struct ImgviewScript {
    bool active = false;
    bool finished = false;
    std::size_t index = 0;
    int wait_ticks = 0;
    int wait_book_ticks = 0;   // SIMP-38：wait_book 已等 tick 数
    std::vector<std::string> lines;
    std::string dir;
};
ImgviewScript g_imgview_script;

imgview::Mode imgview_mode_of(const std::string& s) {
    if (s == "actual" || s == "100" || s == "1") return imgview::Mode::Actual;
    if (s == "double" || s == "200" || s == "2") return imgview::Mode::Double;
    return imgview::Mode::Fit;
}

// 确定性图案（逐像素可预期）：1:1 断言时脚本侧能独立算出每个像素该是什么。
std::vector<std::uint8_t> imgview_synth(int w, int h) {
    std::vector<std::uint8_t> px(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const std::size_t i = (static_cast<std::size_t>(y) * w + x) * 4;
            px[i + 0] = static_cast<std::uint8_t>((x * 7 + y * 13) & 0xFF);
            px[i + 1] = static_cast<std::uint8_t>((x ^ y) & 0xFF);
            px[i + 2] = static_cast<std::uint8_t>(((x / 3) + y * 5) & 0xFF);
            px[i + 3] = 255;
        }
    }
    return px;
}

std::string imgview_state_line() {
    widgets::Widget* focus = widgets::Widget::focus_widget();
    const char* focusName = imgview::has_focus() ? "viewer"
                            : (focus == g_host.canvas ? "canvas" : (focus ? "other" : "none"));
    imgview::State st;
    char buf[512];
    if (!imgview::state(st)) {
        std::snprintf(buf, sizeof(buf), "open=0 focus=%s", focusName);
        return buf;
    }
    std::snprintf(buf, sizeof(buf),
                  "open=1 mode=%d scale=%.4f dpr=%.3f view=%dx%d client=%dx%d img=%dx%d"
                  " dst=%d,%d,%d,%d src=%.2f,%.2f focus=%s",
                  st.mode, st.scale, st.dpr, st.view_w, st.view_h, st.client_w, st.client_h,
                  st.img_w, st.img_h, st.dst_x, st.dst_y, st.dst_w, st.dst_h, st.src_x, st.src_y,
                  focusName);
    return buf;
}

// SIMP-38：当前文档里全部 <img>（文档序），供 imgs / click_pick 共用。
void imgview_collect_imgs(std::vector<litehtml::element::ptr>& out) {
    out.clear();
    std::function<void(const litehtml::element::ptr&)> walk =
        [&](const litehtml::element::ptr& el) {
            if (!el) return;
            if (std::strcmp(el->get_tagName(), "img") == 0) out.push_back(el);
            for (const auto& c : el->children()) walk(c);
        };
    if (g_host.active && g_host.active->doc) walk(g_host.active->doc->root());
}

void imgview_script_step(const std::string& dir) {
    ImgviewScript& sc = g_imgview_script;
    std::error_code ec;
    if (!sc.active) {
        if (sc.finished) return;
        if (!std::filesystem::exists(dir + "sr_test_imgview.txt")) return;
        std::ifstream f(dir + "sr_test_imgview.txt");
        std::string line;
        while (std::getline(f, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
            if (!line.empty() && line[0] != '#') sc.lines.push_back(line);
        }
        f.close();
        std::filesystem::remove(dir + "sr_test_imgview.txt", ec);
        sc.active = true;
        sc.index = 0;
        sc.dir = dir;
        std::ofstream os(dir + "sr_test_imgview_log.txt", std::ios::trunc);
        os << "script=" << sc.lines.size() << " steps\n";
        os.flush();
        return;
    }
    if (sc.wait_ticks > 0) { --sc.wait_ticks; return; }

    std::ofstream os(sc.dir + "sr_test_imgview_log.txt", std::ios::app);
    if (sc.index >= sc.lines.size()) {
        sc.active = false;
        sc.finished = true;
        os << "done=1\n";
        os.flush();
        return;
    }
    const std::string line = sc.lines[sc.index++];
    std::istringstream iss(line);
    std::string cmd;
    iss >> cmd;
    auto log_state = [&](const std::string& what, bool ok) {
        os << what << (ok ? " ok" : " miss") << " " << imgview_state_line() << "\n";
        os.flush();
    };
    if (cmd == "wait") {
        int ticks = 1;
        iss >> ticks;
        sc.wait_ticks = std::max(1, ticks);
        return;
    }
    if (cmd == "wait_book") {
        // 等到正文文档真的排出来（doc_h>1），否则 imgs/click_pick 读到的是空文档。
        int max_ticks = 600;
        iss >> max_ticks;
        const bool ready = g_host.active && g_host.active->doc &&
                           static_cast<float>(g_host.active->doc->height()) > 1.0f;
        if (!ready) {
            if (++sc.wait_book_ticks > max_ticks) {
                os << "wait_book timeout ticks=" << sc.wait_book_ticks << "\n";
                os.flush();
                return;
            }
            --sc.index;   // 本行重跑
            return;
        }
        os << "wait_book ok doc_h=" << static_cast<int>(static_cast<float>(g_host.active->doc->height())) << "\n";
        os.flush();
        sc.wait_book_ticks = 0;
        return;
    }
    if (cmd == "page_next") {
        // 走真实键盘翻页（SDLK_PAGEDOWN → 画布 KEY_DOWN handler）。
        int n = 1;
        iss >> n;
        for (int i = 0; i < n; ++i) {
            if (!g_host.canvas) break;
            post_key(g_host.canvas, SDLK_PAGEDOWN);
        }
        log_state("page_next " + std::to_string(n), true);
        return;
    }
    if (cmd == "open") {
        std::string what;
        iss >> what;
        bool ok = false;
        if (what.rfind("synth:", 0) == 0) {
            int w = 0, h = 0;
            if (std::sscanf(what.c_str() + 6, "%dx%d", &w, &h) == 2 && w > 0 && h > 0 &&
                g_host.canvas) {
                ok = imgview::open(imgview_synth(w, h), w, h, g_host.canvas, [] {
                    if (g_host.canvas) g_host.canvas->set_focus();
                });
            }
        } else {
            ok = imgview::open_from_cache(what, [] {
                if (g_host.canvas) g_host.canvas->set_focus();
            });
        }
        log_state("open " + what, ok);
        return;
    }
    if (cmd == "mode") {
        std::string m;
        iss >> m;
        imgview::set_mode(imgview_mode_of(m));
        log_state("mode " + m, imgview::visible());
        return;
    }
    if (cmd == "mode_at") {
        std::string m;
        int x = 0, y = 0;
        iss >> m >> x >> y;
        imgview::set_mode_at(imgview_mode_of(m), x, y);
        log_state("mode_at " + m, imgview::visible());
        return;
    }
    if (cmd == "pan") {
        int dx = 0, dy = 0;
        iss >> dx >> dy;
        imgview::pan_by(dx, dy);
        log_state("pan", imgview::visible());
        return;
    }
    if (cmd == "key") {
        std::string k;
        iss >> k;
        int code = 0;
        if (k == "esc") code = SDLK_ESCAPE;
        else if (k == "plus") code = '+';
        else if (k == "minus") code = '-';
        else if (k == "left") code = SDLK_LEFT;
        else if (k == "right") code = SDLK_RIGHT;
        else if (k == "up") code = SDLK_UP;
        else if (k == "down") code = SDLK_DOWN;
        bool sent = false;
        if (code) {
            widgets::Widget* focus = widgets::Widget::focus_widget();
            if (focus) {
                post_key(focus, code);
                sent = true;
            }
        }
        log_state("key " + k, sent);
        return;
    }
    if (cmd == "click_img") {
        // 走真实点击链路打开插图：按 src 子串找到 img 元素，取其盒中心派发真实鼠标事件。
        std::string needle;
        iss >> needle;
        litehtml::element::ptr hit;
        std::function<void(const litehtml::element::ptr&)> find =
            [&](const litehtml::element::ptr& el) {
                if (!el || hit) return;
                if (std::strcmp(el->get_tagName(), "img") == 0) {
                    const char* src = el->get_attr("src");
                    if (src && std::string(src).find(needle) != std::string::npos) { hit = el; return; }
                }
                for (const auto& child : el->children()) find(child);
            };
        if (g_host.active && g_host.active->doc) find(g_host.active->doc->root());
        bool sent = false;
        int atX = -1, atY = -1;
        if (hit && g_host.canvas) {
            const litehtml::position pos = hit->get_placement();
            const sel::Point cp = sel::doc_to_client(pos.x + pos.width / 2,
                                                     pos.y + pos.height / 2,
                                                     current_view_mapping());
            atX = static_cast<int>(cp.x);
            atY = static_cast<int>(cp.y);
            post_click(g_host.canvas, atX, atY);
            sent = true;
        }
        os << "click_img " << needle << (sent ? " ok" : " miss") << " at=" << atX << "," << atY
           << " " << imgview_state_line() << "\n";
        os.flush();
        return;
    }
    if (cmd == "imgs") {
        // SIMP-38：列出当前文档里每个 <img> 的文档盒与当前视图下的客户区矩形，
        // 供脚本挑「图中心」坐标（判据 A 的命中矩形与光标坐标同源）。
        std::vector<litehtml::element::ptr> imgs;
        imgview_collect_imgs(imgs);
        const sel::ViewMapping vm = current_view_mapping();
        for (std::size_t i = 0; i < imgs.size(); ++i) {
            const litehtml::position pos = imgs[i]->get_placement();
            const sel::Point a = sel::doc_to_client(pos.x, pos.y, vm);
            const sel::Point b = sel::doc_to_client(pos.x + pos.width, pos.y + pos.height, vm);
            const char* src = imgs[i]->get_attr("src");
            os << "img" << i << " src=" << (src ? src : "-") << " doc="
               << static_cast<int>(pos.x) << "," << static_cast<int>(pos.y) << " "
               << static_cast<int>(pos.width) << "x" << static_cast<int>(pos.height)
               << " client=" << static_cast<int>(a.x) << "," << static_cast<int>(a.y) << "-"
               << static_cast<int>(b.x) << "," << static_cast<int>(b.y) << "\n";
        }
        os << "imgs=" << imgs.size() << " doc_h="
           << (g_host.active && g_host.active->doc ? static_cast<int>(static_cast<float>(g_host.active->doc->height())) : 0)
           << "\n";
        os.flush();
        return;
    }
    if (cmd == "click_pick") {
        // 单击第 N 张图（按文档序）的中心。默认走平台真实命中测试；尾参数 canvas = 直接
        // 派给画布 handler（绕过平台 hit_test），用来把「事件被谁接走」与「命中/建窗」分开。
        int idx = 0;
        std::string via;
        iss >> idx >> via;
        std::vector<litehtml::element::ptr> imgs;
        imgview_collect_imgs(imgs);
        bool sent = false;
        int cx = -1, cy = -1;
        char rect[128] = "-";
        if (idx >= 0 && static_cast<std::size_t>(idx) < imgs.size() && g_host.canvas) {
            const litehtml::position pos = imgs[idx]->get_placement();
            const sel::ViewMapping vm = current_view_mapping();
            const sel::Point c = sel::doc_to_client(pos.x + pos.width / 2.0f,
                                                    pos.y + pos.height / 2.0f, vm);
            const sel::Point a = sel::doc_to_client(pos.x, pos.y, vm);
            const sel::Point b = sel::doc_to_client(pos.x + pos.width, pos.y + pos.height, vm);
            cx = static_cast<int>(c.x);
            cy = static_cast<int>(c.y);
            std::snprintf(rect, sizeof(rect), "%d,%d-%d,%d", static_cast<int>(a.x),
                          static_cast<int>(a.y), static_cast<int>(b.x), static_cast<int>(b.y));
            if (via == "canvas") {
                post_click(g_host.canvas, cx, cy);
            } else if (via == "double") {
                post_dclick(g_host.canvas, cx, cy);
            } else {
                post_click(g_host.canvas, cx, cy);
            }
            sent = true;
        }
        os << "click_pick " << idx << " via=" << (via.empty() ? "platform" : via)
           << (sent ? " ok" : " miss") << " at=" << cx << "," << cy << " client_rect=" << rect
           << " " << imgview_state_line() << "\n";
        os.flush();
        return;
    }
    if (cmd == "platform_click") {
        // 走平台真实命中测试派发（SIMP-38）：与真实鼠标只差 SDL 事件解析。
        int x = 0, y = 0;
        iss >> x >> y;
        post_click(g_host.canvas, x, y);
        log_state("platform_click " + std::to_string(x) + "," + std::to_string(y), true);
        return;
    }
    if (cmd == "click" || cmd == "click_view") {
        int x = 0, y = 0;
        iss >> x >> y;
        widgets::Widget* target = g_host.canvas;
        if (cmd == "click_view") target = imgview::has_focus() ? widgets::Widget::focus_widget() : nullptr;
        bool sent = false;
        if (target) {
            post_click(target, x, y);
            sent = true;
        }
        log_state(cmd, sent);
        return;
    }
    if (cmd == "png") {
        std::string name;
        iss >> name;
        std::string d = sc.dir;
        while (!d.empty() && (d.back() == '/' || d.back() == '\\')) d.pop_back();
        const std::string out = fs_parent_u8(d) + "/shots/" + name;
        const bool ok = imgview::save_png(out);
        os << "png " << name << (ok ? " ok" : " miss") << " out=" << out << "\n";
        os.flush();
        return;
    }
    if (cmd == "winpng") {
        // SIMP-38：抓**窗口表面**（SDL 上屏的那一份），与 imgview::save_png（合成帧）
        // 分属两层像素；两者不一致就是「画了但没上屏」。
        std::string name;
        iss >> name;
        std::string d = sc.dir;
        while (!d.empty() && (d.back() == '/' || d.back() == '\\')) d.pop_back();
        std::string shotErr;
        const std::string out = fs_parent_u8(d) + "/shots/" + name;
        const bool dirReady = ensure_shot_dir(out, shotErr);
        bool ok = false;
        if (dirReady && imgview::visible()) {
            // 查看器是独立顶层弹窗：抓它自己的窗口表面（上屏像素）。
            ok = imgview::save_surface_png(out);
        } else if (dirReady && g_host.canvas) {
            for (int i = 0; i < 2; ++i) {
                g_host.canvas->invalidate();
                g_host.canvas->invalidate_now();
                widgets::App::instance().yield();
            }
            ok = draw::DumpWindowPng(g_host.canvas, out);
        }
        os << "winpng " << name << (ok ? " ok" : " miss") << " dir=" << (dirReady ? 1 : 0)
           << " err=" << (dirReady ? std::string("-") : shotErr) << " out=" << out << " "
           << imgview_state_line() << "\n";
        os.flush();
        return;
    }
    if (cmd == "close") {
        imgview::close();
        log_state("close", true);
        return;
    }
    if (cmd == "state") {
        os << "state " << imgview_state_line() << "\n";
        os.flush();
        return;
    }
    os << "unknown=" << line << "\n";
    os.flush();
}

static void poll_test_hooks_body()
{
    const std::string dir = settings_dir();
    if (dir.empty()) return;
    // 快速空扫：一次目录遍历代替每次 tick 约 80 次 exists 探测。
    poll_hooks_part1(dir);
    poll_hooks_part2(dir);
    poll_hooks_part3(dir);
    poll_hooks_part4(dir);
    poll_platform_sel_probes(dir);
    // SIMP-38：插图查看器脚本钩子（sr_test_imgview.txt）此前**没有被任何地方调用**，
    // 文件永远不被消费（「看起来有、其实没做」的又一例）。接到同一轮 poll 里。
    imgview_script_step(dir);

}

} // namespace ui_portable

#else

namespace ui_portable {
void poll_test_hooks() {}
} // namespace ui_portable

#endif // SR_ENABLE_TEST_HOOKS
