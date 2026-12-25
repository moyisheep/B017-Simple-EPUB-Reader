// DiagCommands.cpp — 诊断通道上的应用层命令（SIMP-31 迁移的第一批十条）。
//
// 与 TestHooks.cpp 的文件钩子并行存在（迁移策略：先并行，验证通过后按命令逐个删钩子）。
// 每条命令的处理器在 UI 线程执行（由 TestHooks 的定时器泵进来），因此可以安全地
// 直接调用宿主 API 与 wx 控件。
//
// 错误一律走 Reply::error 并带可读原因：不做「静默忽略」——文件钩子那套「两开关
// 缺一就什么都不发生」的行为在这里必须变成明确报错。
#include "DiagCommands.h"
#include "DiagChannel.h"

#if defined(SR_ENABLE_TEST_HOOKS) && SR_ENABLE_TEST_HOOKS

#include "HostInternal.h"
#include "WxPortableHost.h"
#include "AppTheme.h"
#include "AppSettings.h"

#include "../Book/TextUtil.h"   // bookutil::os_path：UTF-8 路径 → 平台路径
#include "../Core/Theme.h"
#include "../Widgets/ScreenCoords.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#include "../Widgets/Widgets.h"

// 宿主内部 API（g_host / settings_dir / scroll_by …）都在 ui_portable 命名空间里，
// 与 TestHooks.cpp 同口径。
namespace ui_portable {

namespace {

using diag::Reply;

bool safe_output_name(std::string& name)
{
    while (!name.empty() && (name.back() == '\r' || name.back() == '\n')) name.pop_back();
    if (name.empty() || name.size() > 128) return false;
    if (name == "." || name == "..") return false;
    if (name.find("..") != std::string::npos) return false;
    for (unsigned char c : name) {
        if (!(std::isalnum(c) || c == '.' || c == '_' || c == '-')) return false;
    }
    return true;
}

// 取证产物目录：与文件钩子同一口径（settings 目录的兄弟目录 shots/），脚本不用改路径。
std::string shot_path(const std::string& name)
{
    std::string dir = settings_dir();
    while (!dir.empty() && (dir.back() == '/' || dir.back() == '\\')) dir.pop_back();
    const std::string shots = fs_parent_u8(dir) + "/shots/";
    std::error_code ec;
    std::filesystem::create_directories(bookutil::os_path(shots), ec);
    return shots + name;
}

void pump_events(int rounds = 1)
{
    for (int i = 0; i < rounds; ++i) {
        widgets::App::instance().yield();
    }
}

std::string number(double v, int digits = 3)
{
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*f", digits, v);
    return std::string(buf);
}

std::string active_state()
{
    TabState* a = g_host.active;
    if (!a) return std::string("active=0\n");
    std::string out;
    out += "active=1\n";
    out += "book=" + (a->path.empty() ? std::string("-") : a->path) + "\n";
    out += "chapters=" + std::to_string(a->book ? static_cast<int>(a->book->get_spine().size()) : 0) + "\n";
    out += "spine=" + std::to_string(a->cur_spine) + "\n";
    out += "scroll=" + number(a->scroll_y, 1) + "\n";
    out += "doc_h=" + number(a->doc_h, 1) + "\n";
    out += "zoom=" + number(a->zoom) + "\n";
    out += "page_mode=" + std::to_string(g_cfg.page_mode) + "\n";
    out += "continuous=" + std::string(continuous_active() ? "1" : "0") + "\n";
    out += "fxl=" + std::string(fxl_continuous_active() ? "1" : "0") + "\n";
    out += "font_size=" + std::to_string(g_cfg.font_size) + "\n";
    out += "document_width=" + std::to_string(g_cfg.document_width) + "\n";
    out += "theme_id=" + std::to_string(theme::id()) + "\n";
    out += "dark=" + std::string(theme::is_dark() ? "1" : "0") + "\n";
    out += "tabs=" + std::to_string(static_cast<int>(g_host.tabStates.size())) + "\n";
    out += "home=" + std::string(a->homeActive ? "1" : "0") + "\n";
    out += "doc=" + std::string(a->doc ? "1" : "0") + "\n";
    out += "target=" + std::to_string(a->target ? a->target->width() : 0) + "x" +
           std::to_string(a->target ? a->target->height() : 0) + "\n";
    out += "error=" + (a->lastError.empty() ? std::string("-") : a->lastError) + "\n";
    return out;
}

// 预设名 → 预设号：按 theme::preset_name_key 的返回值匹配，不硬编码枚举。
int preset_by_name(const std::string& want)
{
    std::string needle;
    for (char c : want) needle.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    for (int id = 0; id < 8; ++id) {
        const char* key = theme::preset_name_key(id);
        if (!key) continue;
        std::string k;
        for (const char* p = key; *p; ++p) k.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(*p))));
        if (k.find(needle) != std::string::npos) return id;
    }
    return -1;
}

// ---------------------------------------------------------------- 命令处理器

Reply cmd_book_open(const std::vector<std::string>& args)
{
    if (args.empty() || args[0].empty()) return Reply::error("book.open 需要 1 个参数：书文件路径");
    const std::string path = args[0];
    std::error_code ec;
    if (!std::filesystem::exists(bookutil::os_path(path), ec)) {
        return Reply::error("book.open 找不到文件：" + path + "（os 错误：" +
                            (ec ? ec.message() : std::string("无此路径")) + "）");
    }
    if (!open_book(path)) return Reply::error("book.open 被宿主拒绝：" + path);
    // 开书是异步的：等到 book/doc 就绪再回，避免客户端「刚返回就截图」抓空页。
    for (int i = 0; i < 2000; ++i) {
        TabState* a = g_host.active;
        if (a && a->book && a->doc) {
            return Reply::success("book=" + path + "\nchapters=" +
                                  std::to_string(static_cast<int>(a->book->get_spine().size())) +
                                  "\nspine=" + std::to_string(a->cur_spine));
        }
        pump_events();
        SDL_Delay(10);
    }
    return Reply::error("book.open 已受理但 20 s 内未就绪：" + path +
                        "（book/doc 仍为空，检查 lastError）");
}

Reply cmd_view_screenshot(const std::vector<std::string>& args)
{
    if (args.empty()) return Reply::error("view.screenshot 需要 1 个参数：PNG 文件名");
    std::string name = args[0];
    if (!safe_output_name(name)) return Reply::error("view.screenshot 文件名非法（只允许字母数字 . _ -，且不含 ..）：" + name);
    TabState* a = g_host.active;
    if (!a || !a->target) return Reply::error("view.screenshot 当前没有画布（未开书？）");
    const std::string out = shot_path(name);
    if (g_host.canvas) {
        g_host.canvas->invalidate();
        pump_events();
    }
    // 优先落屏帧（用户所见，含选区高亮）；基帧无效时回落离屏目标。
    sync_display_frame(a);
    const widgets::Image& win = a->displayFrame;
    bool ok = false;
    std::string src;
    int width = 0, height = 0;
    if (a->baseFrameValid && win.ok() && win.data()) {
        ok = win.save_png(out);
        if (ok) {
            src = "window";
            width = win.width();
            height = win.height();
        }
    }
    if (!ok) {
        ok = a->target->save_png(out);
        if (ok) {
            src = "target";
            width = a->target->width();
            height = a->target->height();
        }
    }
    if (!ok) return Reply::error("view.screenshot 写 PNG 失败：" + out);
    return Reply::success("out=" + out + "\nsrc=" + src + "\nw=" + std::to_string(width) +
                          "\nh=" + std::to_string(height));
}

Reply cmd_view_scroll(const std::vector<std::string>& args)
{
    if (args.empty()) return Reply::error("view.scroll 需要至少 1 个参数：dy（像素/滚轮增量）");
    const int dy = std::atoi(args[0].c_str());
    int steps = 1;
    if (args.size() >= 2) {
        steps = std::atoi(args[1].c_str());
        if (steps < 1) steps = 1;
    }
    if (steps > 512) return Reply::error("view.scroll 步数 " + std::to_string(steps) + " 超出上限 512");
    if (!g_host.active) return Reply::error("view.scroll 当前没有活动标签");
    for (int i = 0; i < steps; ++i) {
        scroll_by(dy);
        pump_events();
    }
    return Reply::success(active_state());
}

Reply cmd_view_page(const std::vector<std::string>& args)
{
    if (args.empty()) return Reply::error("view.page 需要 1 个参数：delta（+1 下一页 / -1 上一页）");
    const int delta = std::atoi(args[0].c_str());
    if (delta == 0) return Reply::error("view.page delta 不能为 0（没有「翻 0 页」这个语义）");
    if (!g_host.active) return Reply::error("view.page 当前没有活动标签");
    page_delta(delta);
    pump_events();
    return Reply::success(active_state());
}

Reply cmd_view_zoom(const std::vector<std::string>& args)
{
    if (args.empty()) return Reply::error("view.zoom 需要 1 个参数：倍率因子（>0，与滚轮缩放同一链路）");
    const double factor = std::atof(args[0].c_str());
    if (!(factor > 0.0)) return Reply::error("view.zoom 倍率必须 > 0，收到：" + args[0]);
    if (!g_host.active) return Reply::error("view.zoom 当前没有活动标签");
    zoom_delta(static_cast<float>(factor));
    pump_events();
    return Reply::success(active_state());
}

Reply cmd_state_dump(const std::vector<std::string>& args)
{
    (void)args;
    return Reply::success(active_state());
}

Reply cmd_input_click(const std::vector<std::string>& args)
{
    if (args.size() < 2) return Reply::error("input.click 需要 2 个参数：x y（客户区 DIP 坐标）");
    if (!g_host.canvas) return Reply::error("input.click 当前没有画布（未开书？）");
    const int x = std::atoi(args[0].c_str());
    const int y = std::atoi(args[1].c_str());
    SDL_Window* win = g_host.canvas->sdl_window();
    if (!win) return Reply::error("input.click 画布没有 SDL 窗口");
    const widgets::Rect cr = g_host.canvas->rect();
    const SDL_WindowID wid = SDL_GetWindowID(win);
    const double sc = widgets::window_dip_scale(win);
    SDL_Event ev{};
    ev.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    ev.button.timestamp = SDL_GetTicksNS();
    ev.button.windowID = wid;
    ev.button.button = SDL_BUTTON_LEFT;
    ev.button.down = true;
    ev.button.clicks = 1;
    ev.button.x = static_cast<float>((cr.x + x) * sc);
    ev.button.y = static_cast<float>((cr.y + y) * sc);
    SDL_PushEvent(&ev);
    pump_events();
    SDL_Event up{};
    up.type = SDL_EVENT_MOUSE_BUTTON_UP;
    up.button.timestamp = SDL_GetTicksNS();
    up.button.windowID = wid;
    up.button.button = SDL_BUTTON_LEFT;
    up.button.down = false;
    up.button.clicks = 1;
    up.button.x = static_cast<float>((cr.x + x) * sc);
    up.button.y = static_cast<float>((cr.y + y) * sc);
    SDL_PushEvent(&up);
    pump_events();
    if (g_host.active) scroll_trace_record(3, static_cast<float>(g_host.active->scroll_y), x, y);
    return Reply::success("x=" + std::to_string(x) + "\ny=" + std::to_string(y) + "\n" + active_state());
}

Reply cmd_find_query(const std::vector<std::string>& args)
{
    if (args.empty() || args[0].empty()) return Reply::error("find.query 需要 1 个参数：查询词");
    open_find_bar();
    if (!g_host.findText) return Reply::error("find.query 查找框没有创建出来（宿主状态异常）");
    g_host.findText->SetValue(widgets::to_wide(args[0]));
    run_find_impl();
    int hits = -1;
    for (int i = 0; i < 200; ++i) {
        pump_events();
        SDL_Delay(10);
        if (g_host.findHits && g_host.findHits->Queried()) {
            hits = g_host.findHits->Count();
            break;
        }
    }
    if (hits < 0) return Reply::error("find.query 查询 \"" + args[0] + "\" 2 s 内没有完成（命中列表未就绪）");
    return Reply::success("query=" + args[0] + "\nhits=" + std::to_string(hits) + "\n" + active_state());
}

Reply cmd_export_png(const std::vector<std::string>& args)
{
    if (args.empty()) return Reply::error("export.png 需要 1 个参数：PNG 文件名");
    std::string name = args[0];
    if (!safe_output_name(name)) return Reply::error("export.png 文件名非法（只允许字母数字 . _ -，且不含 ..）：" + name);
    TabState* a = g_host.active;
    if (!a || !a->target) return Reply::error("export.png 当前没有离屏画布（未开书？）");
    const std::string out = shot_path(name);
    if (g_host.canvas) {
        g_host.canvas->invalidate();
        pump_events();
    }
    if (!a->target->save_png(out)) return Reply::error("export.png 写 PNG 失败：" + out);
    return Reply::success("out=" + out + "\nw=" + std::to_string(a->target->width()) +
                          "\nh=" + std::to_string(a->target->height()));
}

Reply cmd_theme_set(const std::vector<std::string>& args)
{
    if (args.empty()) return Reply::error("theme.set 需要 1 个参数：预设号或预设名（light/sepia/green/contrast/dark）");
    int id = -1;
    const std::string& want = args[0];
    const bool numeric = !want.empty() &&
        std::all_of(want.begin(), want.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
    if (numeric) id = std::atoi(want.c_str());
    else id = preset_by_name(want);
    if (id < 0) return Reply::error("theme.set 无法识别的预设：" + want +
                                    "（可用：0-4 或 light/sepia/green/contrast/dark）");
    if (!app_theme::apply_preset(id)) return Reply::error("theme.set 预设号无效：" + std::to_string(id));
    apply_theme_and_relayout();
    pump_events();
    return Reply::success("theme_id=" + std::to_string(theme::id()) + "\ndark=" +
                          std::string(theme::is_dark() ? "1" : "0"));
}

Reply cmd_diag_commands(const std::vector<std::string>& args)
{
    (void)args;
    std::string out;
    for (const std::string& name : diag::registry().names()) out += name + "\n";
    return Reply::success(out);
}

} // namespace

} // namespace ui_portable

namespace diag {

void register_app_commands()
{
    Registry& reg = registry();
    // 注册点字符串写进重名报错里，撞名时能直接看到两处位置。
    reg.add("book.open", &ui_portable::cmd_book_open, DIAG_SITE);
    reg.add("view.screenshot", &ui_portable::cmd_view_screenshot, DIAG_SITE);
    reg.add("view.scroll", &ui_portable::cmd_view_scroll, DIAG_SITE);
    reg.add("view.page", &ui_portable::cmd_view_page, DIAG_SITE);
    reg.add("view.zoom", &ui_portable::cmd_view_zoom, DIAG_SITE);
    reg.add("state.dump", &ui_portable::cmd_state_dump, DIAG_SITE);
    reg.add("input.click", &ui_portable::cmd_input_click, DIAG_SITE);
    reg.add("find.query", &ui_portable::cmd_find_query, DIAG_SITE);
    reg.add("export.png", &ui_portable::cmd_export_png, DIAG_SITE);
    reg.add("theme.set", &ui_portable::cmd_theme_set, DIAG_SITE);
    reg.add("diag.commands", &ui_portable::cmd_diag_commands, DIAG_SITE);
}

} // namespace diag

#endif // SR_ENABLE_TEST_HOOKS
