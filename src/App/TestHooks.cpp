// C1：从 HostContract.cpp 机械搬迁的测试钩子模块（纯搬迁，行为不变）。
#include "HostInternal.h"
#include "FlowPlan.h"
#include "HostImageUtil.h"
#include "UiKit.h"          // uikit::ToU8（IME 钩子回写文本值）
#include "../Book/TextUtil.h"
#include <atomic>   // 状态 dump 的采样序号（只增，让读端能判断是否读到旧文件）
#include "../Platform/Platform.h"   // plat::ui_scale_factor：子窗口采帧按设备像素分配位图
#include "FootnotePopup.h"
#include "ImageViewer.h"   // 插图查看器钩子：合成帧落 PNG / 状态取证
#include "AppTheme.h"
#include "GotoCommands.h"   // Ctrl+G 跳转条：真实输入/回车路径 + 状态断言
#include "SettingsWindow.h"
#include "StatsWindow.h"
#include "UiMenuBar.h"
#include "../Engine/FootnoteNotes.h"
#include "../Render/SdlBackend.h"   // render::run_text_bench：文本单价分解探针
#include "../Render/SdlFont.h"      // take_glyph_raster_stats：首绘长帧的栅格化分段
#include "PrelayoutTypes.h"        // g_prelaidRequested：在途预排版请求数（首绘归因）
#include "DiagChannel.h"    // SIMP-31：命名空间化诊断通道（与文件钩子并行）
#include "DiagCommands.h"

#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <sstream>
#include <functional>
#include <thread>
#include <wx/app.h>
#include <wx/dcclient.h>
#include <wx/dcmemory.h>
#include <wx/dcscreen.h>
#include <wx/image.h>

#if defined(SR_ENABLE_TEST_HOOKS) && SR_ENABLE_TEST_HOOKS

// UiMenuBar.cpp 提供：当前弹层链根/最深层窗口（MSW wxPopupWindow 不进
// wxTopLevelWindows，测试钩子无法枚举，只能直取）。
wxWindow* uimenu_test_popup(bool deepest);

namespace ui_portable {

namespace {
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

// 查找浮层取证：父面板自绘 + 命中列表子窗分别 Blit 后合成 PNG（跨平台）。
bool capture_find_bar_png(const std::string& out)
{
    if (!g_host.findBar || out.empty()) return false;
    for (int i = 0; i < 3; ++i) {
        g_host.findBar->Refresh(false);
        g_host.findBar->Update();
        wxTheApp->Yield(true);
        wxMilliSleep(30);
    }
    const wxSize sz = g_host.findBar->GetClientSize();
    if (sz.x <= 0 || sz.y <= 0) return false;
    // 位图必须按**设备像素**分配（DIP × ui_scale）：面板内容是按 scale 绘制的，
    // 早先按 DIP 分配只会截到左侧 1/scale，看起来像「面板被裁」，其实是捕获口径错。
    // 24 位位图：窗口 DC 的 Blit 不提供有效 alpha，32 位捕获存 PNG 后文字会被
    // 半透明通道吞掉（深色字在白底上几乎不可见）。
    const double scale = std::max(0.01, g_host.findBar->GetContentScaleFactor());
    const int pw = static_cast<int>(std::ceil(sz.x * scale));
    const int ph = static_cast<int>(std::ceil(sz.y * scale));
    wxBitmap bmp(pw, ph, 24);
    {
        wxMemoryDC mem(bmp);
        {
            wxClientDC dc(g_host.findBar);
            // Blit 的 w/h 是**源 DIP**，内部按源 DC 的 scale 换算成设备像素。
            mem.Blit(wxPoint(0, 0), sz, &dc, wxPoint(0, 0));
        }
        if (g_host.findHits && g_host.findHits->IsShown()) {
            g_host.findHits->Refresh(false);
            g_host.findHits->Update();
            const wxSize ls = g_host.findHits->GetClientSize();
            if (ls.x > 0 && ls.y > 0) {
                wxBitmap lb(static_cast<int>(std::ceil(ls.x * scale)),
                            static_cast<int>(std::ceil(ls.y * scale)), 24);
                wxMemoryDC lm(lb);
                { wxClientDC ldc(g_host.findHits); lm.Blit(wxPoint(0, 0), ls, &ldc, wxPoint(0, 0)); }
                lm.SelectObject(wxNullBitmap);
                const wxPoint pos = g_host.findHits->GetPosition();
                // 目标 DC 是 1:1 设备像素位图，落点同样要乘 scale。
                mem.DrawBitmap(lb, wxPoint(static_cast<int>(std::lround(pos.x * scale)),
                                           static_cast<int>(std::lround(pos.y * scale))));
            }
        }
    }
    // 取证三件套：分配尺寸 / 绘制范围（面板 DIP × scale）/ 墨迹包围盒。
    // 判据：bbox 右缘贴近 pw 且内容缺失 = 真裁；pw < sz*scale = 捕获裁；
    //       bbox 远小于 (pw,ph) 且集中在左上 = 缩放没应用。
    {
        int bx0 = pw, by0 = ph, bx1 = -1, by1 = -1;
        {
            wxImage img = bmp.ConvertToImage();
            if (img.IsOk()) {
                const unsigned char* data = img.GetData();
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
            }
        }
        std::fprintf(stderr, "[findcap] dip=%dx%d scale=%.3f bitmap=%dx%d ink=[%d,%d..%d,%d]\n",
                     sz.x, sz.y, scale, pw, ph, bx0, by0, bx1, by1);
        std::fflush(stderr);
    }
    return bmp.SaveFile(wxString::FromUTF8(out.c_str()), wxBITMAP_TYPE_PNG);
}
} // namespace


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
    const wxPoint at(static_cast<int>(cp.x), static_cast<int>(cp.y));
    if (out_x) *out_x = at.x;
    if (out_y) *out_y = at.y;
    auto* h = g_host.canvas->GetEventHandler();
    wxMouseEvent mv(wxEVT_MOTION); mv.SetPosition(at);
    h->ProcessEvent(mv);
    wxMouseEvent down(wxEVT_LEFT_DOWN); down.SetPosition(at);
    h->ProcessEvent(down);
    wxMouseEvent up(wxEVT_LEFT_UP); up.SetPosition(at);
    h->ProcessEvent(up);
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
        const wxPoint origin = g_host.canvas->GetScreenPosition();
        os << " canvasOrig=" << origin.x << "," << origin.y;
        if (has_popup) {
            // 合成截图用：浮层相对画布左上的 DIP 偏移（画布 PNG 按 DIP 分配）。
            const double scale = std::max(0.01, plat::ui_scale_factor());
            os << " popupInCanvas=" << static_cast<int>((px - origin.x) / scale)
               << "," << static_cast<int>((py - origin.y) / scale);
        }
    }
    wxWindow* focus = wxWindow::FindFocus();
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
        wxWindow* focus = wxWindow::FindFocus();
        bool sent = false;
        if (focus) {
            wxKeyEvent ev(wxEVT_CHAR_HOOK, WXK_ESCAPE);
            ev.SetEventObject(focus);
            focus->GetEventHandler()->ProcessEvent(ev);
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
            auto* h = g_host.canvas->GetEventHandler();
            wxMouseEvent down(wxEVT_LEFT_DOWN); down.SetPosition(wxPoint(x, y));
            h->ProcessEvent(down);
            wxMouseEvent up(wxEVT_LEFT_UP); up.SetPosition(wxPoint(x, y));
            h->ProcessEvent(up);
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
    wxWindow* focus = wxWindow::FindFocus();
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
    if (cmd == "open") {
        std::string what;
        iss >> what;
        bool ok = false;
        if (what.rfind("synth:", 0) == 0) {
            int w = 0, h = 0;
            if (std::sscanf(what.c_str() + 6, "%dx%d", &w, &h) == 2 && w > 0 && h > 0 &&
                g_host.canvas && g_host.canvas->GetParent()) {
                const wxPoint pos = g_host.canvas->GetPosition();
                const wxSize sz = g_host.canvas->GetSize();
                ok = imgview::open(imgview_synth(w, h), w, h, g_host.canvas->GetParent(),
                                   pos.x, pos.y, sz.GetWidth(), sz.GetHeight(), [] {
                                       if (g_host.canvas) g_host.canvas->SetFocus();
                                   });
            }
        } else {
            ok = imgview::open_from_cache(what, [] {
                if (g_host.canvas) g_host.canvas->SetFocus();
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
        if (k == "esc") code = WXK_ESCAPE;
        else if (k == "plus") code = '+';
        else if (k == "minus") code = '-';
        else if (k == "left") code = WXK_LEFT;
        else if (k == "right") code = WXK_RIGHT;
        else if (k == "up") code = WXK_UP;
        else if (k == "down") code = WXK_DOWN;
        bool sent = false;
        if (code) {
            wxWindow* focus = wxWindow::FindFocus();
            if (focus) {
                wxKeyEvent ev(wxEVT_CHAR_HOOK, code);   // 走真实 char-hook 链路
                ev.SetEventObject(focus);
                sent = focus->GetEventHandler()->ProcessEvent(ev);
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
            auto* h = g_host.canvas->GetEventHandler();
            wxMouseEvent mv(wxEVT_MOTION); mv.SetPosition(wxPoint(atX, atY)); h->ProcessEvent(mv);
            wxMouseEvent down(wxEVT_LEFT_DOWN); down.SetPosition(wxPoint(atX, atY)); h->ProcessEvent(down);
            wxMouseEvent up(wxEVT_LEFT_UP); up.SetPosition(wxPoint(atX, atY)); h->ProcessEvent(up);
            sent = true;
        }
        os << "click_img " << needle << (sent ? " ok" : " miss") << " at=" << atX << "," << atY
           << " " << imgview_state_line() << "\n";
        os.flush();
        return;
    }
    if (cmd == "click" || cmd == "click_view") {
        int x = 0, y = 0;
        iss >> x >> y;
        wxWindow* target = g_host.canvas;
        if (cmd == "click_view") target = imgview::has_focus() ? wxWindow::FindFocus() : nullptr;
        bool sent = false;
        if (target) {
            auto* h = target->GetEventHandler();
            wxMouseEvent down(wxEVT_LEFT_DOWN);
            down.SetPosition(wxPoint(x, y));
            down.SetEventObject(target);
            h->ProcessEvent(down);
            wxMouseEvent up(wxEVT_LEFT_UP);
            up.SetPosition(wxPoint(x, y));
            up.SetEventObject(target);
            h->ProcessEvent(up);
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

// 点图全屏取证用（HostContract.cpp 提供）：翻页模式判定与命中下标。
bool img_click_turn_active();
int img_click_index_at(int x, int y);
int hover_text_cache_hit();
int hover_text_cache_miss();
int hover_text_select_one_calls();

static void poll_test_hooks_body()
{
    const std::string dir = settings_dir();
    if (dir.empty()) return;
    // 快速空扫：一次目录遍历代替每次 tick 约 80 次 exists 探测。
    {
        std::error_code ec;
        bool any = false;
        for (std::filesystem::directory_iterator it(bookutil::os_path(dir), ec), end; !ec && it != end; it.increment(ec)) {
            const auto u8 = it->path().filename().u8string();
            const std::string n(reinterpret_cast<const char*>(u8.data()), u8.size());
            if (n.rfind("sr_test_", 0) == 0) { any = true; break; }
        }
        if (!ec && !any) return;
    }
    // 钩子文件清理一律走 error_code 重载：Windows 下流未关/句柄占用时删除会触发
    // 共享违例，抛 filesystem_error；本回调在 wx 定时器线程，逃逸异常会冒泡到主循环
    // 弹模态异常框（模态泵重入定时器叠加成栈溢出）。清理失败静默忽略即可。
    std::error_code hookEc;

#include "hooks/book.inc"
#include "hooks/views.inc"
#include "hooks/render.inc"
#include "hooks/pages.inc"
#include "hooks/misc.inc"
#include "hooks/selection.inc"
#include "hooks/toc.inc"
}

} // namespace ui_portable

#else

namespace ui_portable {
void poll_test_hooks() {}
} // namespace ui_portable

#endif // SR_ENABLE_TEST_HOOKS
