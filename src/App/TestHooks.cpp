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

    {
        // 只有拿到非空路径才算消费。旧写法无论读没读到都 remove()，一次瞬时读失败
        // （重命名/共享违例、半写）就把开书命令静默吞掉：crumbs 里连 book: open 都不留，
        // 外部只看到「开书超时」。读空就留给下一 tick 重试；长期为空（写坏的坏文件）
        // 超时后照样删，免得目录扫描被它一直拉着走。
        static int s_openEmptyStreak = 0;
        std::string path;
        {
            std::ifstream f(dir + "sr_test_open.txt");
            if (f) {
                std::getline(f, path);
                while (!path.empty() && (path.back() == '\r' || path.back() == '\n')) path.pop_back();
            }
        }
        bool consumed = false;
        if (!path.empty()) {
            open_book(path);
            consumed = true;
            s_openEmptyStreak = 0;
        } else if (++s_openEmptyStreak > 100) {
            consumed = true;
            s_openEmptyStreak = 0;
        }
        if (consumed) std::filesystem::remove(dir + "sr_test_open.txt", hookEc);
    }
    {
        std::ifstream f(dir + "sr_test_switch.txt");
        if (f) {
            int target = -1;
            f >> target;
            if (target >= 0 && target < static_cast<int>(g_host.tabStates.size()))
                host::tabs_switch(target);
        }
        f.close();
        std::filesystem::remove(dir + "sr_test_switch.txt", hookEc);
    }
    {
        std::ifstream f(dir + "sr_test_close_tab.txt");
        if (f) {
            int target = -1;
            f >> target;
            if (target >= 0) host::tabs_close(target);
        }
        f.close();
        std::filesystem::remove(dir + "sr_test_close_tab.txt", hookEc);
    }
    {
        // 优雅退出钩子（ASan 覆盖退出期路径用）：外部投放 sr_test_quit.txt 后，
        // 走真实关闭链 wxFrame::Close(true) → wxEVT_CLOSE_WINDOW（record_flush_now /
        // destroy_host / 回写窗口与全局设置）→ 主循环正常结束 → 静态析构。
        // 外部 taskkill（不带 /F = WM_CLOSE）在这套 wx 兼容壳上不生效、CloseMainWindow
        // 也拿不到主窗口句柄，进程只能被 /F 杀掉，退出期析构因此进不了 ASan；
        // 本钩子是那条路径唯一的进程内入口。
        // 必须经 CallAfter 延到本轮定时器回调之外：本函数正跑在 wx 定时器栈上，
        // 直接 Close 会在回调栈未退时拆掉宿主对象。
        if (std::filesystem::exists(dir + "sr_test_quit.txt", hookEc)) {
            std::filesystem::remove(dir + "sr_test_quit.txt", hookEc);
            wxFrame* frame = parent_frame();
            std::ofstream rf(dir + "sr_test_quit_done.txt", std::ios::trunc);
            // 留证：证明钩子真的进了，且记下关闭前宿主状态（无 tab = 错误页/首页路径）。
            rf << "quit requested tabs=" << g_host.tabStates.size()
               << " active=" << (g_host.active ? 1 : 0)
               << " book=" << (g_host.active && g_host.active->book ? 1 : 0)
               << " frame=" << (frame ? 1 : 0) << std::endl;
            rf.close();
            if (frame) {
                wxTheApp->CallAfter([frame]() { frame->Close(true); });
            } else if (wxTheApp) {
                wxTheApp->ExitMainLoop();
            }
        }
    }
    {
        // 条带复用自检闸门：把「条带合成出来的基帧」与「同一状态整帧重绘」逐字节
        // 比较。两者相等 ⇒ 条带复用没有留下任何旧行/鬼影；不等 ⇒ 输出首个差异 offset。
        if (std::filesystem::exists(dir + "sr_test_strip_gate.txt")) {
            std::filesystem::remove(dir + "sr_test_strip_gate.txt", hookEc);
            std::ofstream rf(dir + "sr_test_strip_gate_done.txt", std::ios::trunc);
            TabState* a = g_host.active;
            if (rf && a && a->baseFrame.Ok() && a->baseFrameValid) {
                auto hash_frame = [](const wxImage& img) {
                    const unsigned char* p = img.GetData();
                    if (!p) return std::uint64_t{0};
                    const std::size_t n = static_cast<std::size_t>(img.GetWidth()) *
                                          static_cast<std::size_t>(img.GetHeight()) * 3u;
                    std::uint64_t h = 1469598103934665603ull;
                    for (std::size_t i = 0; i < n; ++i)
                        h = (h ^ p[i]) * 1099511628211ull;
                    return h;
                };
                const int w0 = a->baseFrame.GetWidth();
                const int h0 = a->baseFrame.GetHeight();
                const std::uint64_t composed = hash_frame(a->baseFrame);
                invalidate_base_frame();
                if (g_host.canvas) {
                    g_host.canvas->Refresh(false);
                    g_host.canvas->Update();
                    if (wxTheApp) wxTheApp->Yield(true);
                }
                const std::uint64_t redrawn = hash_frame(a->baseFrame);
                // 单像素所有者断言：落屏帧（displayFrame 镜像）必须与基帧逐字节一致。
                // 若有人重新引入「窗口表面单独平移」，镜像与基帧就会分叉 → mirror_equal=0。
                sync_display_frame(a);
                const std::uint64_t mirror = a->displayFrame.Ok() ? hash_frame(a->displayFrame) : 0;
                rf << "composed=" << composed
                   << " redrawn=" << redrawn
                   << " mirror_equal=" << (mirror == composed ? 1 : 0)
                   << " equal=" << (composed == redrawn ? 1 : 0)
                   << " w=" << w0 << " h=" << h0
                   << " spine=" << a->cur_spine
                   << " scroll=" << a->scroll_y << '\n';
            }
        }
    }
    {
        // 连续流绘制计划取证：转储 flow::plan 的切片表 + 相邻切片接缝误差 +
        // 单元就绪状态；可选第二行给定截图文件名，则先强制一次整帧离屏渲染
        // 再落 PNG（流式条带帧的 target 只有条带高，不能直接当截图）。
        if (std::filesystem::exists(dir + "sr_test_flow_plan.txt")) {
            std::string shot;
            { std::ifstream f(dir + "sr_test_flow_plan.txt"); std::getline(f, shot); }
            std::filesystem::remove(dir + "sr_test_flow_plan.txt", hookEc);
            std::ofstream rf(dir + "sr_test_flow_plan_done.txt", std::ios::trunc);
            TabState* a = g_host.active;
            if (rf && a && a->book && book_metrics_active()) {
                const double vh = static_cast<double>(viewport_h_doc());
                const double g = stream_global_y();
                const flow::Plan sliced = flow::plan(a->bookMetrics, g, vh);
                rf << "spine=" << a->cur_spine
                   << " scroll=" << a->scroll_y
                   << " g=" << g
                   << " plan_g=" << sliced.global
                   << " total=" << a->bookMetrics.total()
                   << " prefix=" << a->bookMetrics.prefix(a->cur_spine)
                   << " ah=" << a->bookMetrics.height(stream_anchor_unit())
                   << " doc_h=" << a->doc_h
                   << " vh=" << vh
                   << " zoom=" << a->zoom
                   << " slices=" << sliced.slices.size() << '\n';
                double worst_gap = 0.0;
                bool have_previous = false;
                double previous_bottom = 0.0;
                int ready = 0;
                for (const flow::Slice& slice : sliced.slices) {
                    bool is_ready = true;
                    if (resolve_scroll_mode() == ScrollMode::ChapterStream) {
                        is_ready = (slice.unit == a->cur_spine) ||
                                   (a->contStream.count(slice.unit) > 0 &&
                                    a->contStream.at(slice.unit).doc != nullptr);
                    }
                    if (is_ready) ++ready;
                    if (have_previous) {
                        const double gap = slice.clip_top - previous_bottom;
                        if (std::fabs(gap) > std::fabs(worst_gap)) worst_gap = gap;
                    }
                    previous_bottom = slice.clip_top + slice.clip_height;
                    have_previous = true;
                    rf << "slice unit=" << slice.unit
                       << " top=" << slice.top
                       << " h=" << slice.height
                       << " clip_top=" << slice.clip_top
                       << " clip_h=" << slice.clip_height
                       << " ready=" << (is_ready ? 1 : 0) << '\n';
                }
                rf << "seam_gap=" << worst_gap
                   << " ready=" << ready << "/" << sliced.slices.size() << '\n';
            }
            if (!shot.empty() && normalize_shot_name(shot)) {
                while (!shot.empty() && (shot.back() == '\r' || shot.back() == '\n'))
                    shot.pop_back();
                std::string d = dir;
                while (!d.empty() && (d.back() == '/' || d.back() == '\\')) d.pop_back();
                const std::string out = fs_parent_u8(d) + "/shots/" + shot;
                invalidate_base_frame();
                if (g_host.canvas) {
                    g_host.canvas->Refresh(false);
                    g_host.canvas->Update();
                    if (wxTheApp) wxTheApp->Yield(true);
                }
                const bool ok = g_host.active->target &&
                                g_host.active->target->save_png(out);
                std::ofstream rd(dir + "sr_test_flow_plan_png.txt", std::ios::trunc);
                if (rd) rd << "ok=" << (ok ? 1 : 0) << " out=" << out << '\n';
            }
        }
    }
    {
        if (std::filesystem::exists(dir + "sr_test_snapshot.txt")) {
            write_test_snapshot();
            std::filesystem::remove(dir + "sr_test_snapshot.txt", hookEc);
        }
    }
    {
        // SIMP-22 渲染浪费审计：绘制/整形/解码计数快照（请求文件首行写 reset 或 dump）。
        // dump 会把「自上次 dump 以来」的增量写进结果文件，然后清零——因此按
        // 「reset → 做一个动作 → dump」的顺序取一次动作的计数分母。
        if (std::filesystem::exists(dir + "sr_test_waste.txt")) {
            std::string verb = "dump";
            { std::ifstream f(dir + "sr_test_waste.txt"); if (f) std::getline(f, verb); }
            while (!verb.empty() && (verb.back() == '\r' || verb.back() == '\n')) verb.pop_back();
            std::filesystem::remove(dir + "sr_test_waste.txt", hookEc);
            if (verb == "reset") {
                reset_waste_counts();
                (void)render::sdl_detail::take_glyph_cache_stats();
                (void)render::sdl_detail::take_shape_call_stats();
                PortableContainer::img_decode_count().store(0, std::memory_order_relaxed);
                { std::ofstream rf(dir + "sr_test_waste_dump.txt", std::ios::trunc); rf << "reset=1\n"; }
            } else {
                const WasteCounts w = peek_waste_counts();
                const render::sdl_detail::GlyphCacheStats gs =
                    render::sdl_detail::take_glyph_cache_stats();
                const render::sdl_detail::ShapeCallStats ss =
                    render::sdl_detail::take_shape_call_stats();
                const long long decodes =
                    PortableContainer::img_decode_count().exchange(0, std::memory_order_relaxed);
                reset_waste_counts();
                std::ofstream rf(dir + "sr_test_waste_dump.txt", std::ios::trunc);
                if (rf) {
                    TabState* a = g_host.active;
                    rf << "paint_frames=" << w.paint_frames
                       << " paint_home=" << w.paint_home
                       << " paint_drag=" << w.paint_drag
                       << " paint_unit=" << w.paint_unit
                       << " paint_band=" << w.paint_band
                       << " paint_strip=" << w.paint_strip
                       << " paint_full=" << w.paint_full << '\n';
                    rf << "layout_ui=" << w.layout_ui
                       << " layout_worker=" << w.layout_worker
                       << " present_convert=" << w.present_convert << '\n';
                    rf << "glyph_lookups=" << gs.lookups
                       << " glyph_misses=" << gs.misses << '\n';
                    rf << "shape_calls=" << ss.shape_calls
                       << " shape_codepoints=" << ss.shape_codepoints
                       << " cover_lookups=" << ss.cover_lookups
                       << " cover_fc_matches=" << ss.cover_fc_matches
                       << " draw_text_calls=" << ss.draw_text_calls << '\n';
                    rf << "img_decodes=" << decodes << '\n';
                    rf << "book=" << (a && a->book ? 1 : 0)
                       << " spine=" << (a ? a->cur_spine : -1)
                       << " scroll=" << (a ? a->scroll_y : -1.0f)
                       << " doc_h=" << (a ? a->doc_h : -1.0f)
                       << " vh=" << viewport_h_doc()
                       << " zoom=" << (a ? a->zoom : -1.0f) << '\n';
                    rf.flush();
                }
            }
        }
    }
    {
        // C 阶段冒烟：字体选择页导出 PNG（第 1 行输出路径，第 2 行可选过滤词）。
        if (std::filesystem::exists(dir + "sr_test_fontpage.txt")) {
            std::string out, query;
            { std::ifstream f(dir + "sr_test_fontpage.txt"); std::getline(f, out); std::getline(f, query); }
            for (std::string* s : { &out, &query })
                while (!s->empty() && (s->back() == '\r' || s->back() == '\n')) s->pop_back();
            std::filesystem::remove(dir + "sr_test_fontpage.txt", hookEc);
            if (!out.empty()) dump_font_page_png(out, query);
        }
    }
    {
        // 统计页 PNG：第 1 行输出路径，第 2 行滚动偏移，第 3 行页码（0 概览/1 书目/2 节律/3 章节），
        // 第 4..6 行可选：书目序号（>=0 打开章节页）/ 排序列（1 标题 2 占比 3 时长 4 开书 5 均单次 6 最后）/ 1 降序 0 升序。
        if (std::filesystem::exists(dir + "sr_test_statspage.txt")) {
            std::string out, scroll, page, bookIdx, sortCol, sortDesc;
            { std::ifstream f(dir + "sr_test_statspage.txt");
              std::getline(f, out); std::getline(f, scroll); std::getline(f, page);
              std::getline(f, bookIdx); std::getline(f, sortCol); std::getline(f, sortDesc); }
            for (std::string* s : { &out, &scroll, &page, &bookIdx, &sortCol, &sortDesc })
                while (!s->empty() && (s->back() == '\r' || s->back() == '\n')) s->pop_back();
            std::filesystem::remove(dir + "sr_test_statspage.txt", hookEc);
            if (!out.empty())
                dump_stats_page_png(out, scroll.empty() ? 0 : std::atoi(scroll.c_str()),
                                    page.empty() ? 0 : std::atoi(page.c_str()),
                                    bookIdx.empty() ? -1 : std::atoi(bookIdx.c_str()),
                                    sortCol.empty() ? -1 : std::atoi(sortCol.c_str()),
                                    sortDesc.empty() ? -1 : std::atoi(sortDesc.c_str()));
        }
    }
    {
        // 统计页交互自测：焦点环（Tab 序列 / Shift-Tab / Enter）与 hover 命中文案。
        // 结果写 sr_test_statsinput_done.txt；无参数，存在即触发。
        if (std::filesystem::exists(dir + "sr_test_statsinput.txt")) {
            std::filesystem::remove(dir + "sr_test_statsinput.txt", hookEc);
            const std::string line = stats_win::input_selftest();
            if (FILE* f = plat::fopen_utf8(dir + "sr_test_statsinput_done.txt", "wb")) {
                std::fwrite(line.data(), 1, line.size(), f);
                std::fclose(f);
            }
            std::printf("%s", line.c_str());
            std::fflush(stdout);
        }
    }
    {
        // 统计页切范围自测：第 1 行 = 页码序列（逗号分隔，0=7 天 / 1=30 天 / 2=全部），
        // 第 2 行 = 稳定等待毫秒（默认 1500）。结果写 sr_test_statsseq_done.txt。
        if (std::filesystem::exists(dir + "sr_test_statsseq.txt")) {
            std::string seq, settle;
            { std::ifstream f(dir + "sr_test_statsseq.txt");
              std::getline(f, seq); std::getline(f, settle); }
            for (std::string* s : { &seq, &settle })
                while (!s->empty() && (s->back() == '\r' || s->back() == '\n')) s->pop_back();
            std::filesystem::remove(dir + "sr_test_statsseq.txt", hookEc);
            std::vector<int> pages;
            std::size_t start = 0;
            while (start <= seq.size() && !seq.empty()) {
                const std::size_t comma = seq.find(',', start);
                const std::string token = seq.substr(start, comma == std::string::npos
                                                               ? std::string::npos
                                                               : comma - start);
                if (!token.empty()) pages.push_back(std::atoi(token.c_str()));
                if (comma == std::string::npos) break;
                start = comma + 1;
            }
            if (pages.empty()) {
                std::printf("statsseq: empty page list, hook ignored\n");
            } else {
                const int settleMs = settle.empty() ? 1500 : std::atoi(settle.c_str());
                const std::string line = stats_win::switch_selftest(pages, settleMs);
                if (FILE* f = plat::fopen_utf8(dir + "sr_test_statsseq_done.txt", "wb")) {
                    std::fwrite(line.data(), 1, line.size(), f);
                    std::fclose(f);
                }
                std::printf("%s", line.c_str());
                std::fflush(stdout);
            }
        }
    }
    {
        // C 阶段冒烟：设置页导出 PNG（第 1 行输出路径，第 2 行可选滚动偏移，第 3 行可选页码）。
        if (std::filesystem::exists(dir + "sr_test_setpage.txt")) {
            std::string out, scroll, page, drop;
            { std::ifstream f(dir + "sr_test_setpage.txt"); std::getline(f, out); std::getline(f, scroll); std::getline(f, page); std::getline(f, drop); }
            for (std::string* s : { &out, &scroll, &page, &drop })
                while (!s->empty() && (s->back() == '\r' || s->back() == '\n')) s->pop_back();
            std::filesystem::remove(dir + "sr_test_setpage.txt", hookEc);
            if (!out.empty())
                dump_settings_page_png(out, scroll.empty() ? 0 : std::atoi(scroll.c_str()),
                                       page.empty() ? 0 : std::atoi(page.c_str()), drop);
        }
    }

    // P5 冒烟钩子：统计对话框 / 偏好对话框 / 无头 CSV 落盘（独立 SR_SETTINGS_DIR 隔离）。
    {
        if (std::filesystem::exists(dir + "sr_test_stats.txt")) {
            int statsPage = 0;
            { std::ifstream f(dir + "sr_test_stats.txt"); if (f) f >> statsPage; }
            std::filesystem::remove(dir + "sr_test_stats.txt", hookEc);
            show_stats_dialog(statsPage);
        }
    }
    {
        if (std::filesystem::exists(dir + "sr_test_prefs.txt")) {
            int prefsPage = 0;
            { std::ifstream f(dir + "sr_test_prefs.txt"); if (f) f >> prefsPage; }
            std::filesystem::remove(dir + "sr_test_prefs.txt", hookEc);
            show_preferences_dialog(prefsPage);
        }
    }
    {
        // B8 冒烟钩子：字体族对话框（独立 SR_SETTINGS_DIR 隔离，不触达真实设置库）。
        if (std::filesystem::exists(dir + "sr_test_font.txt")) {
            std::filesystem::remove(dir + "sr_test_font.txt", hookEc);
            show_font_dialog();
        }
    }
    {
        // C 阶段冒烟：快捷键帮助展示页导出 PNG（文件内容为输出路径）。
        if (std::filesystem::exists(dir + "sr_test_keyhelp.txt")) {
            std::string out;
            { std::ifstream f(dir + "sr_test_keyhelp.txt"); std::getline(f, out); }
            while (!out.empty() && (out.back() == '\r' || out.back() == '\n')) out.pop_back();
            std::filesystem::remove(dir + "sr_test_keyhelp.txt", hookEc);
            if (!out.empty()) dump_shortcut_help_png(out);
        }
    }
    {
        // C 阶段冒烟：自定义主题编辑页导出 PNG（文件内容为输出路径）。
        if (std::filesystem::exists(dir + "sr_test_themepage.txt")) {
            std::string out;
            { std::ifstream f(dir + "sr_test_themepage.txt"); std::getline(f, out); }
            while (!out.empty() && (out.back() == '\r' || out.back() == '\n')) out.pop_back();
            std::filesystem::remove(dir + "sr_test_themepage.txt", hookEc);
            if (!out.empty()) dump_custom_theme_png(out);
        }
    }
    {
        // v2 冒烟钩子：查找条 / 图片窗（独立 SR_SETTINGS_DIR 隔离）。
        // 文件首行可选为查询词：预填并立即执行，便于无头/采帧验证浮层命中列表。
        if (std::filesystem::exists(dir + "sr_test_find.txt")) {
            std::string findQuery, shot;
            { std::ifstream f(dir + "sr_test_find.txt"); std::getline(f, findQuery); std::getline(f, shot); }
            std::filesystem::remove(dir + "sr_test_find.txt", hookEc);
            g_host.findKeepOpen = true;  // 采帧通道：浮层保持可见，不随失焦收起
            open_find_bar();
            if (!findQuery.empty() && g_host.findText) {
                g_host.findText->SetValue(wxString::FromUTF8(findQuery));
                run_find_impl();
            }
            if (!shot.empty()) capture_find_bar_png(shot);
        }
    }
    {
        // C1 冒烟钩子：输入法组字串（预编辑）在查找框里的显示与提交。
        // 行序：查询词 / 预编辑串 / 提交串 / 采帧名前缀（均可空）。走与 SDL 事件相同的入口，
        // 因此在没有真实输入法的无头环境里也能复现「下划线预编辑 → 选词提交一次」。
        if (std::filesystem::exists(dir + "sr_test_ime.txt")) {
            std::string findQuery, preedit, commit, shot;
            {
                std::ifstream f(dir + "sr_test_ime.txt");
                std::getline(f, findQuery);
                std::getline(f, preedit);
                std::getline(f, commit);
                std::getline(f, shot);
            }
            std::filesystem::remove(dir + "sr_test_ime.txt", hookEc);
            g_host.findKeepOpen = true;
            open_find_bar();
            if (g_host.findText) {
                g_host.findText->SetValue(wxString::FromUTF8(findQuery));
                // SetValue 把插入点重置到 0；真实打字时插入点在末尾，钩子也对齐到末尾。
                g_host.findText->SetInsertionPointEnd();
                if (!findQuery.empty()) run_find_impl();
            }
            std::string report;
            if (g_host.findText && !preedit.empty()) {
                const wxString pre = wxString::FromUTF8(preedit);
                wxInjectTextEditing(g_host.findText, pre, static_cast<int>(pre.length()));
                const bool shown = g_host.findText->HasPreedit() &&
                                   g_host.findText->GetPreedit() == pre;
                const bool valueClean = g_host.findText->GetValue() ==
                                        wxString::FromUTF8(findQuery);
                report += "preedit_shown=" + std::string(shown ? "1" : "0") +
                          " value_untouched=" + std::string(valueClean ? "1" : "0") + "\n";
                if (!shot.empty()) capture_find_bar_png(shot + "_preedit.png");
            }
            if (g_host.findText && !commit.empty()) {
                const wxString cmt = wxString::FromUTF8(commit);
                wxInjectTextCommit(g_host.findText, cmt);
                const wxString got = g_host.findText->GetValue();
                // 提交后必须：预编辑清空、提交串只出现一次（重复插入是这里的经典坑）。
                const std::wstring hay = got.wstr();
                const std::wstring needle = cmt.wstr();
                int hits = 0;
                for (size_t at = hay.find(needle); at != std::wstring::npos;
                     at = hay.find(needle, at + needle.size())) {
                    ++hits;
                }
                report += "preedit_cleared=" +
                          std::string(g_host.findText->HasPreedit() ? "0" : "1") +
                          " commit_hits=" + std::to_string(hits) +
                          " value=" + uikit::ToU8(g_host.findText->GetValue()) + "\n";
                run_find_impl();
                if (!shot.empty()) capture_find_bar_png(shot + "_commit.png");
            }
            { std::ofstream out(dir + "ime_check.txt", std::ios::trunc); out << report; }
        }
    }
    {
        // A1-1 冒烟钩子：全书搜索浮层（独立 SR_SETTINGS_DIR 隔离）。
        // 文件首行可选查询词：预填并立即跨章扫描，供无头/采帧验证结果列表。
        if (std::filesystem::exists(dir + "sr_test_find_full.txt")) {
            std::ifstream f(dir + "sr_test_find_full.txt");
            std::string findQuery, second, shot;
            std::getline(f, findQuery);
            std::getline(f, second);
            std::getline(f, shot);
            f.close();  // Windows：先关流再删，避免共享违例导致钩子残留重复触发
            std::filesystem::remove(dir + "sr_test_find_full.txt", hookEc);
            g_host.findKeepOpen = true;
            g_host.fbsAutoJump = second.find("jump") != std::string::npos;
            open_find_full();
            if (!findQuery.empty() && g_host.findText) {
                g_host.findText->SetValue(wxString::FromUTF8(findQuery));
                run_find_impl();  // 显式触发：SetValue 在控件未 realize 时可能不发 TEXT
            }
            // 全书扫描异步：等 worker 回投完成再采帧，否则抓到的是 0/0 扫描中状态。
            for (int i = 0; i < 400 && g_host.fbsCancelVisible && wxTheApp; ++i) {
                wxTheApp->Yield(true);
                wxMilliSleep(10);
            }
            if (!shot.empty()) capture_find_bar_png(shot);
        }
    }
    {
        // v7 取证钩子：搜索命中导航（n / N 与浮层关闭后仍可跳）。
        // 行序：模式（full / chapter）/ 查询词 / 命令序列（next / prev / close，每条一行）。
        // 每条命令后转储「当前命中下标 / 总数 / 当前章 / 章内偏移 / 滚动位置 / 浮层显隐」，
        // 用来验证「连续 n 每次落点不同且按文档顺序前进」与「关浮层后仍有效」。
        if (std::filesystem::exists(dir + "sr_test_find_nav.txt")) {
            std::vector<std::string> lines;
            {
                std::ifstream f(dir + "sr_test_find_nav.txt");
                std::string line;
                while (std::getline(f, line)) {
                    while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
                        line.pop_back();
                    lines.push_back(line);
                }
            }
            std::filesystem::remove(dir + "sr_test_find_nav.txt", hookEc);
            std::ofstream rf(dir + "sr_test_find_nav_result.txt", std::ios::trunc);
            const std::string mode = lines.empty() ? std::string("chapter") : lines[0];
            const std::string query = lines.size() > 1 ? lines[1] : std::string();
            g_host.findKeepOpen = true;   // 采帧/取证期间不因失焦自动收起
            if (mode == "full") open_find_full();
            else open_find_bar();
            if (!query.empty() && g_host.findText) {
                g_host.findText->SetValue(wxString::FromUTF8(query));
                run_find_impl();
            }
            // 全书扫描异步：等 worker 回投完成（与 sr_test_find_full 同口径）。
            for (int i = 0; i < 400 && g_host.fbsCancelVisible && wxTheApp; ++i) {
                wxTheApp->Yield(true);
                wxMilliSleep(10);
            }
            auto dump = [&](int step, const std::string& cmd) {
                if (!rf) return;
                const int sel = g_host.findHits ? g_host.findHits->GetSelection() : -1;
                const int total = g_host.fbsModeFull
                                      ? static_cast<int>(g_host.fbsHits.size())
                                      : static_cast<int>(g_host.active->hitOffsets.size());
                int hitSpine = -1;
                long long hitOff = -1;
                if (g_host.fbsModeFull && sel >= 0 && sel < static_cast<int>(g_host.fbsHits.size())) {
                    hitSpine = g_host.fbsHits[static_cast<size_t>(sel)].spine;
                    hitOff = static_cast<long long>(
                        g_host.fbsHits[static_cast<size_t>(sel)].chapter_offset);
                } else if (sel >= 0 && sel < static_cast<int>(g_host.active->hitOffsets.size())) {
                    hitSpine = g_host.active->cur_spine;
                    hitOff = static_cast<long long>(g_host.active->hitOffsets[static_cast<size_t>(sel)]);
                }
                rf << "step=" << step << " cmd=" << cmd
                   << " mode=" << (g_host.fbsModeFull ? "full" : "chapter")
                   << " sel=" << sel << " total=" << total
                   << " hit_spine=" << hitSpine << " hit_off=" << hitOff
                   << " spine=" << g_host.active->cur_spine
                   << " scroll=" << g_host.active->scroll_y
                   << " bar=" << ((g_host.findBar && g_host.findBar->IsShown()) ? 1 : 0)
                   << " count_text=" << std::string(g_host.findCountText.utf8_str())
                   << "\n";
                rf.flush();
            };
            dump(0, "ready");
            int step = 1;
            for (size_t i = 2; i < lines.size(); ++i) {
                const std::string& cmd = lines[i];
                if (cmd == "next" || cmd == "n") {
                    find_next_impl(true);
                } else if (cmd == "prev" || cmd == "N") {
                    find_next_impl(false);
                } else if (cmd == "close") {
                    g_host.findKeepOpen = false;   // 真的关（不受采帧守卫拦）
                    close_find_bar_impl();
                } else if (!cmd.empty()) {
                    if (rf) {
                        rf << "step=" << step << " cmd=" << cmd << " skipped=1\n";
                        rf.flush();
                    }
                } else {
                    continue;
                }
                if (wxTheApp) wxTheApp->Yield(true);
                dump(step, cmd);
                ++step;
            }
            g_host.findKeepOpen = false;
            if (rf) {
                rf << "done=" << (step - 1) << "\n";
                rf.flush();
            }
        }
    }
    {
        if (std::filesystem::exists(dir + "sr_test_image.txt")) {
            std::filesystem::remove(dir + "sr_test_image.txt", hookEc);
            show_image_dialog();
        }
    }
    {
        if (std::filesystem::exists(dir + "sr_test_csv.txt")) {
            std::filesystem::remove(dir + "sr_test_csv.txt", hookEc);
            StatsData sd;
            stats_load(sd);
            const stats_csv::Report rep = build_csv_report(sd);
            const std::string csv = stats_csv::build_report(rep);
            FILE* fp = plat::fopen_utf8(dir + "smoke_export.csv", "wb");
            if (fp) {
                std::fwrite(csv.data(), 1, csv.size(), fp);
                std::fclose(fp);
            }
        }
    }
    {
        // L1-b 冒烟钩子：触发书内链接导航（href 单行），供无头采帧验证锚跳转后帧。
        if (std::filesystem::exists(dir + "sr_test_nav.txt")) {
            std::string href;
            { std::ifstream f(dir + "sr_test_nav.txt"); std::getline(f, href); }
            std::filesystem::remove(dir + "sr_test_nav.txt", hookEc);
            if (!href.empty()) navigate_link(href);
        }
    }
    {
        // SIMP-9：正文链接返回栈取证钩子。文件名与「书内链接导航」(sr_test_nav.txt)
        // 不重名——同名会被先注册的处理器吃掉（见 CREW 同名钩子事故）。
        // 格式（每行一条，按序执行）：
        //   click <href>   → navigate_link(href)（与真实点击同一条通道）
        //   back           → nav_history_back()
        //   mark <tag>     → 追加一行当前状态到 sr_test_navback_out.txt
        // 每条命令后 yield 直到排版稳定（跨章跳转要等 worker 落地），最多 200 轮。
        if (std::filesystem::exists(dir + "sr_test_navback.txt")) {
            std::vector<std::string> lines;
            {
                std::ifstream f(dir + "sr_test_navback.txt");
                std::string line;
                while (std::getline(f, line))
                    if (!line.empty()) lines.push_back(line);
            }
            std::filesystem::remove(dir + "sr_test_navback.txt", hookEc);
            // 追加而不是截断：驱动脚本会在一次会话里分几次写钩子文件，截断会把
            // 前面几轮的 mark 全冲掉（实测只剩最后一批）。
            std::ofstream out(dir + "sr_test_navback_out.txt", std::ios::app);
            const auto settle = [] {
                for (int i = 0; i < 200; ++i) {
                    if (wxTheApp) wxTheApp->Yield(true);
                    const bool anchored = g_host.active->pendingAnchor;
                    const bool fragment = !g_host.active->pendingFragment.empty();
                    // doc_h>1：文档已排版（只有 doc 指针不代表布局完成，
                    // 实测过早返回会读到 doc_h=1，位置比较全变 0==0 的空断言）。
                    if (!anchored && !fragment && g_host.active->doc &&
                        g_host.active->doc_h > 1.0f)
                        return i;
                }
                return 200;
            };
            const auto mark = [&out](const std::string& tag) {
                out << "tag=" << (tag.empty() ? "-" : tag)
                    << " spine=" << g_host.active->cur_spine
                    << " scroll=" << g_host.active->scroll_y
                    << " doc_h=" << g_host.active->doc_h
                    << " depth=" << g_host.active->navHistory.size()
                    << " n=" << (g_host.active->book
                           ? static_cast<int>(g_host.active->book->get_spine().size()) : 0)
                    << "\n";
                out.flush();   // 每行 flush：脚本常以强杀收尾，攒批会整批丢失
            };
            out << "run steps=" << lines.size() << "\n";
            for (const std::string& line : lines) {
                const std::size_t sp = line.find(' ');
                const std::string verb = line.substr(0, sp);
                const std::string arg = sp == std::string::npos ? std::string()
                                                                : line.substr(sp + 1);
                if (verb == "click") {
                    navigate_link(arg);
                    settle();
                } else if (verb == "click-spine") {
                    // 跨章用例：按 spine 序号模拟一次"跨章链接跳转"（压栈 + 切章）。
                    // ⚠️ 它**压栈+切章，绕过链接解析**（不解析 href、不走 navigate_link）。
                    // 只用它验返回栈与跨章恢复；**不要拿它证明"链接跳转正常"**——
                    // 那条要走上面的 `click <href>`。（将来谁用它测链接，会测错东西。）
                    const int target = std::atoi(arg.c_str());
                    if (g_host.active->book &&
                        target >= 0 &&
                        target < static_cast<int>(g_host.active->book->get_spine().size())) {
                        nav_history_push_current();
                        g_host.active->cur_spine = target;
                        g_host.active->pendingFragment.clear();
                        g_host.active->scroll_y = 0.0f;
                        render_current_chapter();
                    }
                    settle();
                } else if (verb == "back") {
                    const bool ok = nav_history_back();
                    settle();
                    out << "back_ok=" << (ok ? 1 : 0) << "\n";
                    out.flush();
                } else if (verb == "mark") {
                    mark(arg);
                }
            }
            mark("end");
        }
    }
    {
        // 冒烟钩子：合成滚轮滚动（首行步数、次行每步 dy），每步 wxYield 让
        // 预取/绘制按真实事件循环推进；结果写 sr_test_scroll_done.txt。
        if (std::filesystem::exists(dir + "sr_test_scroll.txt")) {
            // 唯一处理器（旧版还有一个只读 dy 的重名处理器，先到先吃文件，同一份内容
            // 会被解释成两种意思：只写一个数字时曾被读成 steps=N × dy=200）。
            // 格式：首行步数、次行每步 dy；**只写一个数字时视为 dy（steps=1）**。
            int steps = 1;
            int dy = 40;
            {
                std::ifstream f(dir + "sr_test_scroll.txt");
                if (f) {
                    int a = 0, b = 0;
                    if (f >> a) {
                        if (f >> b) { steps = a; dy = b; }
                        else { steps = 1; dy = a; }
                    }
                }
            }
            std::filesystem::remove(dir + "sr_test_scroll.txt", hookEc);
            seg_reset();
            const bool noYield = std::getenv("SR_SCROLL_NOYIELD") != nullptr;
            for (int i = 0; i < steps; ++i) {
                scroll_by(dy);
                if (!noYield && wxTheApp) wxTheApp->Yield(true);
            }
            std::ofstream rf(dir + "sr_test_scroll_done.txt", std::ios::trunc);
            if (rf) {
                rf << "spine=" << g_host.active->cur_spine
                   << " scroll=" << g_host.active->scroll_y
                   << " doc_h=" << g_host.active->doc_h
                   << " next_h=" << cont_next_height()
                   << " cont=" << (continuous_active() ? 1 : 0)
                   << " elig=" << (continuous_handoff_eligible() ? 1 : 0)
                   << " fxl=" << (fxl_continuous_active() ? 1 : 0)
                   << " band=" << (cont_band_active() ? 1 : 0)
                   << " n=" << (g_host.active->book
                       ? static_cast<int>(g_host.active->book->get_spine().size()) : 0)
                   << " metrics=" << (book_metrics_active() ? 1 : 0)
                   << " total=" << (book_metrics_active()
                       ? g_host.active->bookMetrics.total() : 0.0)
                   << " prefix=" << (book_metrics_active()
                       ? g_host.active->bookMetrics.prefix(g_host.active->cur_spine) : 0.0)
                   << " prep=" << prep_chapter_count()
                   << " uiL=" << ui_layout_count()
                   << " wkL=" << worker_layout_count()
                   << " spread=" << (spread_units_active() ? 1 : 0)
                   << " units=" << (book_metrics_active()
                       ? g_host.active->bookMetrics.count() : 0)
                   << " aidx=" << (book_metrics_active() ? stream_anchor_unit() : -1)
                   << " ah=" << (book_metrics_active()
                       ? g_host.active->bookMetrics.height(stream_anchor_unit()) : 0.0)
                   << " cw=" << (g_host.canvas ? g_host.canvas->GetClientSize().GetWidth() : 0)
                   << " ch=" << (g_host.canvas ? g_host.canvas->GetClientSize().GetHeight() : 0);
                seg_dump_all(rf);
                rf << "\n";
            }
        }
    }
    {
        // 阶段 4 冒烟钩子：字号/版宽变化触发整章重排（worker 路径验证）。
        for (const char* name : {"sr_test_fontsize.txt", "sr_test_docwidth.txt"}) {
            if (!std::filesystem::exists(dir + name)) continue;
            int val = 0;
            { std::ifstream f(dir + name); f >> val; }
            std::filesystem::remove(dir + name, hookEc);
            if (std::strcmp(name, "sr_test_fontsize.txt") == 0)
                g_cfg.font_size = std::clamp(val, 8, 72);
            else
                g_cfg.document_width = std::clamp(val, 200, 4000);
            render_current_chapter();
            for (int i = 0; i < 500 && pl_current_pending() && wxTheApp; ++i) {
                wxTheApp->Yield(true);
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            std::ofstream rf(dir + "sr_test_relayout_done.txt", std::ios::trunc);
            if (rf) {
                rf << "font=" << g_cfg.font_size
                   << " width=" << g_cfg.document_width
                   << " spine=" << g_host.active->cur_spine
                   << " scroll=" << g_host.active->scroll_y
                   << " doc_h=" << g_host.active->doc_h
                   << " pending=" << (pl_current_pending() ? 1 : 0)
                   << " uiL=" << ui_layout_count()
                   << " wkL=" << worker_layout_count()
                   << "\n";
            }
        }
    }
    {
        // 主题切换冒烟钩子：验证像素缓存（基帧/单元栅格/滚动高带）随主题失效。
        // preset >= 0：切预设；preset == -1：自定义主题——只改文字/强调/边框并保持
        // content_bg 不变（旧窄键会误命中旧栅格，呈现「颜色只对了一部分」）。
        if (std::filesystem::exists(dir + "sr_test_theme.txt")) {
            int preset = 0;
            { std::ifstream f(dir + "sr_test_theme.txt"); f >> preset; }
            std::filesystem::remove(dir + "sr_test_theme.txt", hookEc);
            g_cfg.theme_mode = 0;
            if (preset >= 0) {
                app_theme::apply_preset(preset);
            } else {
                theme::ThemeTokens tk = theme::current();
                tk.text_primary = ColorRGBA8(255, 200, 40, 40);
                tk.text_secondary = ColorRGBA8(255, 120, 120, 120);
                tk.accent = ColorRGBA8(255, 220, 40, 160);
                tk.border = ColorRGBA8(255, 220, 40, 160);
                theme::derive_surface_tokens(tk);
                app_theme::apply_custom(tk);
            }
            commit_theme_change();
            for (int i = 0; i < 300 && wxTheApp; ++i) {
                wxTheApp->Yield(true);
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            std::ofstream rf(dir + "sr_test_theme_done.txt", std::ios::trunc);
            if (rf) {
                rf << "preset=" << preset << " theme_id=" << theme::id()
                   << " dark=" << (theme::is_dark() ? 1 : 0) << "\n";
            }
        }
    }
    {
        // 夜间图片调暗档位钩子：改档 → 推增益 → 作废位图缓存 → 重绘（验证「改完立即生效」）。
        if (std::filesystem::exists(dir + "sr_test_image_dim.txt")) {
            int v = 1;
            { std::ifstream f(dir + "sr_test_image_dim.txt"); f >> v; }
            std::filesystem::remove(dir + "sr_test_image_dim.txt", hookEc);
            g_cfg.image_dim = std::clamp(v, 0, 2);
            apply_image_dim();
            unit_raster_invalidate();
            g_host.bands[0].valid = false;
            g_host.bands[1].valid = false;
            invalidate_base_frame();
            render_current_chapter();
            for (int i = 0; i < 500 && pl_current_pending() && wxTheApp; ++i) {
                wxTheApp->Yield(true);
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            std::ofstream rf(dir + "sr_test_image_dim_done.txt", std::ios::trunc);
            if (rf) {
                rf << "dim=" << g_cfg.image_dim
                   << " gain=" << image_dim_gain()
                   << " dark=" << (theme::is_dark() ? 1 : 0)
                   << " pending=" << (pl_current_pending() ? 1 : 0)
                   << " spine=" << g_host.active->cur_spine << "\n";
            }
        }
    }
    {
        // 阶段 4 冒烟钩子：当前章纯文本落盘（验证 worker Math/SVG 预处理产物）。
        if (std::filesystem::exists(dir + "sr_test_plain.txt")) {
            std::filesystem::remove(dir + "sr_test_plain.txt", hookEc);
            std::ofstream rf(dir + "sr_test_plain_out.txt", std::ios::trunc);
            if (rf) {
                rf << "spine=" << g_host.active->cur_spine
                   << " size=" << g_host.active->chapterPlain.size() << "\n";
                rf.write(g_host.active->chapterPlain.data(),
                         static_cast<std::streamsize>(g_host.active->chapterPlain.size()));
            }
        }
    {
        // 全屏尸检装置（第一笔，不含开关）：N 轮交替请求真/假全屏，逐轮记录平台层
        // 眼里的窗口状态，并把「调用被吞掉」与「真的切了」分开计数。
        // 存在理由：`ShowFullScreen` 长期恒 false，`WxMainPortable` 那条全屏记忆恢复
        // 路径从没执行过；缺这一层，20 轮验收跑的是空转且看不出来。
        if (std::filesystem::exists(dir + "sr_test_fs_rounds.txt")) {
            int rounds = 20;
            {
                std::ifstream in(dir + "sr_test_fs_rounds.txt");
                std::string line;
                while (std::getline(in, line)) {
                    const auto q = line.find("rounds=");
                    if (q != std::string::npos) rounds = std::atoi(line.c_str() + q + 7);
                }
            }
            std::filesystem::remove(dir + "sr_test_fs_rounds.txt", hookEc);
            if (rounds < 1) rounds = 1;
            if (rounds > 200) rounds = 200;
            std::ofstream rf(dir + "sr_test_fs_rounds_result.txt", std::ios::trunc);
            wxWindow* topWin = g_host.statusRow ? wxGetTopLevelParent(g_host.statusRow) : nullptr;
            wxFrame* frame = dynamic_cast<wxFrame*>(topWin);
            auto field = [](const std::string& s2, const char* key, long long* out) {
                const std::string k = std::string(" ") + key + "=";
                const auto q = s2.find(k);
                if (q == std::string::npos) return false;
                *out = std::atoll(s2.c_str() + q + k.size());
                return true;
            };
            rf << "rounds_planned=" << rounds << " frame=" << (frame ? 1 : 0) << "\n";
            if (frame) rf << "before_all=[" << plat::window_probe_state() << "]" << "\n";
            int ok = 0, effective = 0, zombie = 0;
            for (int i = 0; i < rounds && frame; ++i) {
                const bool want = (i % 2) == 0;
                const bool applied = frame->ShowFullScreen(want, 0);
                for (int k = 0; k < 3; ++k) { wxTheApp->Yield(true); wxMilliSleep(10); }
                const std::string after = plat::window_probe_state();
                long long tops = 0, fs = -1, cw = 0, chh = 0;
                field(after, "tops", &tops);
                field(after, "fs", &fs);
                const auto cp = after.find("client=");
                if (cp != std::string::npos) std::sscanf(after.c_str() + cp + 7, "%lldx%lld", &cw, &chh);
                const bool live = tops > 0 && cw > 0 && chh > 0;
                const bool eff = applied && fs == (want ? 1 : 0);
                if (live) ++ok; else ++zombie;
                if (eff) ++effective;
                rf << "r=" << i << " want=" << (want ? 1 : 0) << " applied=" << (applied ? 1 : 0)
                   << " fs=" << fs << " tops=" << tops << " client=" << cw << "x" << chh
                   << " live=" << (live ? 1 : 0) << " effective=" << (eff ? 1 : 0)
                   << " state=[" << after << "]\n";
                rf.flush();
            }
            rf << "rounds=" << rounds << " ok=" << ok << " effective=" << effective
               << " zombie=" << zombie << " hooks_consumed=1\n";
            rf << "verdict=" << ((zombie == 0 && ok == rounds && frame) ? "ALIVE" : "DEAD")
               << " switch=" << (frame ? (effective == rounds ? "EFFECTIVE"
                                        : (effective == 0 ? "REFUSED_ALL" : "PARTIAL"))
                                       : "NO_FRAME") << "\n";
        }
    }
    {
        // 全屏 chrome 验收（规范 9.1.1）：进全屏 chrome 不显示、退出整帧逐位相同。
        // 技术上无法单独截出「chrome 像素」——菜单栏/状态栏是同一 client 表面上的自绘带，
        // 不是独立顶层窗。所以用三条可证伪的间接指标，限制写进结果文件：
        //   1 menuShown/rowShown：显式显隐状态，全屏期间必须都是 0
        //   2 canvasY/canvasH vs clientH：chrome 在时 canvasY>0 且 canvasH<clientH；
        //     全屏时 canvasY==0 且 canvasH==clientH（几何上没给 chrome 留位置）
        //   3 整幅 client 的 FNV-1a RGB 哈希：退出后必须与进入前逐位相同
        // 限制：哈希是间接指标而非文件逐字节比对，取帧时机差异（光标闪烁等）会假红，
        // 因此同时落 before/after 两张 PNG 供人眼复核。
        if (std::filesystem::exists(dir + "sr_test_fs_chrome.txt")) {
            std::string payload;
            {
                std::ifstream f(dir + "sr_test_fs_chrome.txt");
                std::getline(f, payload);
            }
            std::filesystem::remove(dir + "sr_test_fs_chrome.txt", hookEc);
            const bool hideFirst = payload.find("hide_menu=1") != std::string::npos;
            std::ofstream rf(dir + "sr_test_fs_chrome_result.txt", std::ios::trunc);
            UiMenuBar* bar = nullptr;
            std::function<void(wxWindow*)> findBar = [&](wxWindow* w) {
                if (bar || !w) return;
                for (wxWindow* ch : w->GetChildren()) {
                    if (auto* bb = dynamic_cast<UiMenuBar*>(ch)) { bar = bb; return; }
                    findBar(ch);
                }
            };
            wxWindow* topWin = g_host.statusRow ? wxGetTopLevelParent(g_host.statusRow) : nullptr;
            wxFrame* frame = dynamic_cast<wxFrame*>(topWin);
            if (topWin) findBar(topWin);
            auto menuShown = [&] { return bar ? (bar->IsShown() ? 1 : 0) : -1; };
            auto rowShown = [&] { return g_host.statusRow ? (g_host.statusRow->IsShown() ? 1 : 0) : -1; };
            auto pump = [](int n) {
                for (int i = 0; i < n; ++i) {
                    if (wxTheApp) wxTheApp->Yield(true);
                    wxMilliSleep(30);
                }
            };
            auto capHash = [&](const char* name, unsigned long long* hsh, int* pw, int* ph) -> bool {
                if (!topWin) return false;
                const wxSize sz = topWin->GetClientSize();
                if (sz.x <= 0 || sz.y <= 0) return false;
                wxBitmap bmp(sz.x, sz.y, 24);
                {
                    wxMemoryDC mem;
                    mem.SelectObject(bmp);
                    {
                        wxClientDC dc(topWin);
                        mem.Blit(wxPoint(0, 0), sz, &dc, wxPoint(0, 0));
                    }
                    mem.SelectObject(wxNullBitmap);
                }
                bmp.SaveFile(wxString::FromUTF8((dir + name).c_str()), wxBITMAP_TYPE_PNG);
                const wxImage img = bmp.ConvertToImage();
                if (!img.IsOk() || !img.GetData()) return false;
                const unsigned char* d = img.GetData();
                const size_t n = static_cast<size_t>(sz.x) * sz.y * 3;
                unsigned long long h = 1469598103934665603ULL;
                for (size_t i = 0; i < n; ++i) { h ^= d[i]; h *= 1099511628211ULL; }
                *hsh = h; *pw = sz.x; *ph = sz.y;
                return true;
            };
            auto geom = [&](int* cy, int* chh, int* clh) {
                *cy = g_host.canvas ? g_host.canvas->GetPosition().y : -1;
                *chh = g_host.canvas ? g_host.canvas->GetClientSize().y : -1;
                *clh = topWin ? topWin->GetClientSize().y : -1;
            };

            if (hideFirst) { cmds::execute(cmds::Cmd::ToggleMenuBar); pump(3); }
            const int barBefore = menuShown(), rowBefore = rowShown();
            int cyBefore = -1, chBefore = -1, clBefore = -1;
            geom(&cyBefore, &chBefore, &clBefore);
            unsigned long long hashBefore = 0, hashOut = 0, hashIdle = 0;
            int bw = 0, bh = 0, iw2 = 0, ih2 = 0;
            const bool capBefore = capHash("fs_before.png", &hashBefore, &bw, &bh);
            // 噪声基线：什么都不动，再抓一帧。两帧不同说明「逐字节相同」这条判据在本条
            // 二进制上不可能成立（光标闪烁、悬停高亮等），必须先量出这个底噪再谈残影。
            pump(2);
            capHash("fs_idle.png", &hashIdle, &iw2, &ih2);
            const bool noiseFree = capBefore && hashBefore == hashIdle;
            auto scrollState = [&]() {
                char b[96];
                std::snprintf(b, sizeof(b), "off=%.1f vw=%.1f vh=%.1f",
                              g_host.active ? g_host.active->offset_y_doc : -1.0,
                              static_cast<double>(viewport_w_doc()),
                              static_cast<double>(viewport_h_doc()));
                return std::string(b);
            };
            const std::string scrollBefore = scrollState();


            if (!frame) {
                rf << "frame=0 verdict=NO_FRAME" << "\n";
            } else {
                cmds::execute(cmds::Cmd::ToggleFullScreen);
                pump(6);
                const int fsIn = frame->IsFullScreen() ? 1 : 0;
                const int barIn = menuShown(), rowIn = rowShown();
                int cyIn = -1, chIn = -1, clIn = -1;
                geom(&cyIn, &chIn, &clIn);
                unsigned long long hashIn = 0;
                int iw = 0, ih = 0;
                capHash("fs_in.png", &hashIn, &iw, &ih);

                cmds::execute(cmds::Cmd::ToggleFullScreen);
                pump(6);
                const int fsOut = frame->IsFullScreen() ? 1 : 0;
                const int barOut = menuShown(), rowOut = rowShown();
                int cyOut = -1, chOut = -1, clOut = -1;
                geom(&cyOut, &chOut, &clOut);
                int ow = 0, oh = 0;
                const std::string scrollAfter = scrollState();
                capHash("fs_after.png", &hashOut, &ow, &oh);

                const bool chromeHidden = barIn == 0 && rowIn == 0;
                const bool canvasFull = cyIn == 0 && chIn == clIn && clIn > 0;
                const bool chromeBack = hideFirst ? (barOut == 0) : (barOut == barBefore);
                const bool frameSame = capBefore && hashBefore == hashOut;

                rf << "hide_first=" << (hideFirst ? 1 : 0)
                   << " bar_before=" << barBefore << " row_before=" << rowBefore
                   << " cap=" << (capBefore ? 1 : 0) << " size=" << bw << "x" << bh << "\n";
                rf << "enter=" << fsIn << " chrome_hidden=" << (chromeHidden ? 1 : 0)
                   << " bar_in=" << barIn << " row_in=" << rowIn
                   << " canvasY_in=" << cyIn << " canvasH_in=" << chIn
                   << " clientH_in=" << clIn << " canvas_full=" << (canvasFull ? 1 : 0) << "\n";
                rf << "exit=" << fsOut << " chrome_back=" << (chromeBack ? 1 : 0)
                   << " bar_out=" << barOut << " row_out=" << rowOut
                   << " canvasY_out=" << cyOut << " canvasH_out=" << chOut
                   << " clientH_out=" << clOut << "\n";
                rf << "frame_identical=" << (frameSame ? 1 : 0)
                   << " hash_before=" << hashBefore << " hash_after=" << hashOut << "\n";
                rf << "note=hash_is_FNV1a_over_client_RGB_not_file_bytes; see fs_before.png/fs_after.png" << "\n";
                rf << "noise_free=" << (noiseFree ? 1 : 0)
                   << " hash_idle=" << hashIdle
                   << " canvasY_before=" << cyBefore << " canvasH_before=" << chBefore
                   << " clientH_before=" << clBefore << "\n";
                rf << "scroll_before=[" << scrollBefore << "] scroll_after=[" << scrollAfter << "] scroll_same=" << (scrollBefore == scrollAfter ? 1 : 0) << "\n";
                const bool pass = capBefore && noiseFree && fsIn == 1 && chromeHidden &&
                                  canvasFull && fsOut == 0 && chromeBack && frameSame;
                rf << "verdict=" << (pass ? "PASS"
                                       : (capBefore && !noiseFree ? "NOISY" : "FAIL")) << "\n";
            }
        }
    }
    {
        // 小字渲染取证（缺陷③）：目录行 / 状态栏 / 正文 三处的字体面、字号（DIP 与设备像素）、
        // 基线落在设备像素的分数。同字号同面的三处只要 px 与分数一致，就说明没有「另一套
        // 字形路径」，观感差异来自小字号 + 非整数缩放；另外量出卷行现用的 0.85em+bold。
        // 菜单栏字号诊断：分开量 CJK 与拉丁的墨迹盒（不是行高），并给菜单栏自身高度。
        // 判据用「墨迹高」而不是 GetCharHeight：CJK 走回退字体时 ascent/em 比例与拉丁不同，
        // 行高会掩盖差异，墨迹才不会。
        if (std::filesystem::exists(dir + "sr_test_ui_metrics.txt")) {
            std::filesystem::remove(dir + "sr_test_ui_metrics.txt", hookEc);
            std::ofstream rf(dir + "sr_test_ui_metrics_result.txt", std::ios::trunc);
            UiMenuBar* bar = nullptr;
            std::function<void(wxWindow*)> findBar = [&](wxWindow* w) {
                if (bar || !w) return;
                for (wxWindow* ch : w->GetChildren()) {
                    if (auto* bb = dynamic_cast<UiMenuBar*>(ch)) { bar = bb; return; }
                    findBar(ch);
                }
            };
            if (g_host.statusRow) findBar(wxGetTopLevelParent(g_host.statusRow));
            const double scale = plat::ui_scale_factor() > 0 ? plat::ui_scale_factor() : 1.0;
            rf << "scale=" << scale << "\n";
            auto inkBox = [](wxDC& dc, const wxString& t, int* w, int* h, int* top) {
                const wxSize ext = dc.GetTextExtent(t);
                const int bw = std::max(8, ext.x + 16);
                const int bh = std::max(8, dc.GetCharHeight() + 16);
                wxBitmap bmp(bw, bh, 24);
                {
                    wxMemoryDC mem(bmp);
                    mem.SetBackground(wxBrush(wxColour(255, 255, 255)));
                    mem.Clear();
                    mem.SetFont(dc.GetFont());
                    mem.SetTextForeground(wxColour(0, 0, 0));
                    mem.DrawText(t, 8, 8);
                }
                const wxImage img = bmp.ConvertToImage();
                const unsigned char* px = img.GetData();
                int x0 = -1, y0 = -1, x1 = -1, y1 = -1;
                if (img.IsOk() && px) {
                    for (int y = 0; y < img.GetHeight(); ++y)
                        for (int x = 0; x < img.GetWidth(); ++x) {
                            const unsigned char* q = px + (static_cast<size_t>(y) *
                                static_cast<size_t>(img.GetWidth()) + static_cast<size_t>(x)) * 3;
                            if (q[0] < 160 || q[1] < 160 || q[2] < 160) {
                                if (x0 < 0) x0 = x;
                                if (y0 < 0) y0 = y;
                                x1 = x; y1 = y;
                            }
                        }
                }
                *w = (x0 < 0) ? 0 : (x1 - x0 + 1);
                *h = (y0 < 0) ? 0 : (y1 - y0 + 1);
                *top = (y0 < 0) ? -1 : (y0 - 8);   // 相对绘制基线的墨迹顶（负 = 在基线之上）
            };
            auto dumpFont = [&](const char* who, const wxFont& f, const char* text) {
                if (!f.IsOk()) { rf << who << " err=no_font\n"; return; }
                wxMemoryDC dc;
                dc.SetFont(f);
                const wxString t = wxString::FromUTF8(text);
                int iw = 0, ih = 0, itop = -1;
                inkBox(dc, t, &iw, &ih, &itop);
                rf << who << " face=[" << std::string(f.GetFaceName().utf8_str()) << "]"
                   << " px_dip=" << f.GetPixelSize().y
                   << " px_dev=" << static_cast<double>(f.GetPixelSize().y) * scale
                   << " pt=" << f.GetFractionalPointSize()
                   << " char_h=" << dc.GetCharHeight()
                   << " descent=n/a"
                   << " ext=" << dc.GetTextExtent(t).x << "x" << dc.GetTextExtent(t).y
                   << " ink=" << iw << "x" << ih << " ink_top=" << itop << "\n";
            };
            if (bar) {
                const wxFont mf = bar->GetFont();
                rf << "menubar_h=" << bar->GetSize().y << "\n";
                dumpFont("menu_all", mf, "è§å¾(V)");
                dumpFont("menu_cjk_view", mf, "è§å¾");
                dumpFont("menu_latin_v", mf, "(V)");
                dumpFont("menu_cjk_tool", mf, "å·¥å·");
                dumpFont("menu_latin_g", mf, "(G)");
                dumpFont("menu_cjk_file", mf, "æä»¶");
                dumpFont("menu_latin_f", mf, "(F)");
            } else {
                rf << "menubar=0\n";
            }
            if (g_host.statusRow) {
                dumpFont("status_text", g_host.statusRow->GetFont(), "é¡µ: 1/1 Â· 0%");
                rf << "status_h=" << g_host.statusRow->GetSize().y << "\n";
            }
            if (g_host.toc) dumpFont("toc_row", g_host.toc->GetFont(), "ç¬¬ä¸ç« ");
            rf << "done=1\n";
        }
        if (std::filesystem::exists(dir + "sr_test_font_metrics.txt")) {
            std::filesystem::remove(dir + "sr_test_font_metrics.txt", hookEc);
            std::ofstream rf(dir + "sr_test_font_metrics_dump.txt", std::ios::trunc);
            if (rf) {
                const double scale = plat::ui_scale_factor() > 0 ? plat::ui_scale_factor() : 1.0;
                rf << "scale=" << scale << "\n";
                wxMemoryDC dc;
                const wxString sample =
                    wxString::FromUTF8("Welcome 1/9440 \xE6\x8E\x92\xE7\x89\x88");
                auto dumpOne = [&](const char* who, const wxFont& f, int textY, const char* mark) {
                    if (!f.IsOk()) {
                        rf << who << " err=no_font\n";
                        return;
                    }
                    dc.SetFont(f);
                    const wxSize ext = dc.GetTextExtent(sample);
                    const int ch = dc.GetCharHeight();
                    const double pxDev = static_cast<double>(f.GetPixelSize().y) * scale;
                    rf << who << " face=[" << std::string(f.GetFaceName().utf8_str()) << "]"
                       << " px_dip=" << f.GetPixelSize().y << " px_dev=" << pxDev
                       << " px_dev_frac=" << (pxDev - std::floor(pxDev))
                       << " bold=" << (f.GetWeight() == wxFONTWEIGHT_BOLD ? 1 : 0) << mark
                       << " pt=" << f.GetFractionalPointSize() << " char_h=" << ch
                       << " ext_w=" << ext.x << " text_y=" << textY << "\n";
                };
                if (g_host.toc) dumpOne("toc_row", g_host.toc->GetFont(), 0, "");
                if (g_host.statusRow) dumpOne("status", g_host.statusRow->GetFont(), 2, "");
                if (g_host.canvas) dumpOne("canvas", g_host.canvas->GetFont(), 0, "");
                if (g_host.toc) {
                    wxFont group = g_host.toc->GetFont();
                    const int em = std::max(11, group.GetPixelSize().y);
                    group.SetPixelSize(wxSize(0, std::max(9, static_cast<int>(em * 0.85 + 0.5))));
                    group.MakeBold();
                    dumpOne("toc_group_v8", group, 0, " (0.85em+bold)");
                }
                rf.flush();
            }
        }
    }
    {
        // 目录「全部标题」取证（判据①）：可选一行 `end`（滚到末尾）或 `endall`（先展开全部）。
        // 输出：模型节点数 / 根数 / 可见行数 / 章数 / nav 点总数与解析成功数 / 五段耗时 /
        // 是否撞上限；end 时再给「首屏行数、全部可见行数、末行是否可见并命中」。
        if (std::filesystem::exists(dir + "sr_test_toc_page.txt")) {
            std::string mode;
            { std::ifstream f(dir + "sr_test_toc_page.txt"); std::getline(f, mode); }
            while (!mode.empty() && (mode.back() == '\r' || mode.back() == ' ')) mode.pop_back();
            std::filesystem::remove(dir + "sr_test_toc_page.txt", hookEc);
            std::ofstream rf(dir + "sr_test_toc_page_dump.txt", std::ios::trunc);
            if (rf) {
                const toc_model::Model* m = g_host.toc ? &g_host.toc->GetModel() : nullptr;
                const Book* bk = g_host.active ? g_host.active->book.get() : nullptr;
                int nav = 0;
                int navOk = 0;
                if (bk) {
                    const auto& tocPts = bk->get_ocf_package().toc;
                    nav = static_cast<int>(tocPts.size());
                    for (const auto& np : tocPts)
                        if (np.spine >= 0) ++navOk;
                }
                rf << "toc=" << (g_host.toc ? 1 : 0) << " nodes=" << (m ? m->nodes.size() : 0)
                   << " roots=" << (m ? m->roots.size() : 0)
                   << " rows=" << (g_host.toc ? g_host.toc->RowCount() : 0)
                   << " chapters=" << (m ? m->spineFirst.size() : 0)
                   << " nav=" << nav << " nav_ok=" << navOk
                   << " model_ms=" << toc_model_build_ms()
                   << " rows_ms=" << (g_host.toc ? g_host.toc->LastSetModelMs() : 0.0)
                   << " truncated=" << ((bk && bk->toc_heading_truncated()) ? 1 : 0)
                   << " spine=" << (g_host.active ? g_host.active->cur_spine : -1) << "\n";
                rf << toc_build_phases() << "\n";
                // 垂直节奏取证：前 8 行的行顶与行高（DIP）。相邻行顶之差必须恒为行高，
                // 「卷行紧接 L1 章行」那一段也一样——这就是「没有组间留白」的硬证据。
                if (g_host.toc) {
                    for (int r = 0; r < 8 && r < g_host.toc->RowCount(); ++r) {
                        rf << "row" << r << " top=" << g_host.toc->RowTopForProbe(r)
                           << " h=" << g_host.toc->RowHeightForProbe(r) << "\n";
                    }
                }
                if ((mode == "end" || mode == "endall") && g_host.toc) {
                    if (mode == "endall") {
                        g_host.toc->ExpandAll();
                        if (wxTheApp) wxTheApp->Yield(true);
                    }
                    rf << g_host.toc->VerifyScrollToEnd() << "\n";
                }
                rf.flush();
            }
        }
    }

    }
    {
        // Ctrl+G 跳转条：逐条命令驱动**真实输入路径**（写入承接器 → 重算候选 → 回车导航），
        // 每条命令后落一行 ASCII 状态，供无头断言。文件格式（每行一条命令）：
        //   open | text:<utf8> | down | up | enter | esc | focus
        // enter 会等异步远跳回投完成（与 sr_test_jump 同一套等待）。
        if (std::filesystem::exists(dir + "sr_test_goto.txt")) {
            std::vector<std::string> cmds;
            {
                std::ifstream f(dir + "sr_test_goto.txt");
                std::string line;
                while (std::getline(f, line)) {
                    while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
                    if (!line.empty()) cmds.push_back(line);
                }
            }
            std::filesystem::remove(dir + "sr_test_goto.txt", hookEc);
            std::ofstream rf(dir + "sr_test_goto_dump.txt", std::ios::trunc);
            if (rf) {
                rf << "cmds=" << cmds.size() << "\n";
                for (const std::string& c : cmds) {
                    if (c == "open") {
                        goto_open();
                    } else if (c == "esc") {
                        goto_close();
                    } else if (c == "enter") {
                        goto_submit();
                        // 远跳是异步的：等 worker 回投/采纳，否则断言读到的还是旧 spine。
                        for (int i = 0; i < 500 && pl_jump_pending() && wxTheApp; ++i) {
                            wxTheApp->Yield(true);
                            std::this_thread::sleep_for(std::chrono::milliseconds(10));
                        }
                        for (int i = 0; i < 500 && (pl_jump_pending() || pl_jump_attempts() > 0) && wxTheApp; ++i) {
                            const int before = pl_jump_attempts();
                            wxTheApp->Yield(true);
                            std::this_thread::sleep_for(std::chrono::milliseconds(10));
                            if (pl_jump_attempts() == before && !pl_jump_pending()) break;
                        }
                    } else if (c == "down") {
                        goto_move(+1);
                    } else if (c == "up") {
                        goto_move(-1);
                    } else if (c == "focus") {
                        // 只读状态，不改变任何东西
                    } else if (c == "key:next" || c == "key:prev") {
                        // 「焦点能出」：发一次**真键盘事件**给画布，走 app 自己的翻页 handler。
                        wxKeyEvent ev(wxEVT_KEY_DOWN,
                                      c == "key:next" ? WXK_PAGEDOWN : WXK_PAGEUP);
                        if (g_host.canvas) {
                            ev.SetEventObject(g_host.canvas);
                            g_host.canvas->ProcessEvent(ev);
                        }
                        if (wxTheApp) wxTheApp->Yield(true);
                    } else if (c.rfind("text:", 0) == 0) {
                        goto_set_text(c.substr(5));
                    } else {
                        rf << "unknown=[" << c << "]\n";
                        continue;
                    }
                    rf << "cmd=[" << c << "] " << goto_state_dump("after") << " input_focus="
                       << (goto_input_focused() ? 1 : 0) << "\n";
                    rf.flush();
                }
                rf << "done=1\n";
                rf.flush();
            }
        }
    }
    {
        // 阶段 2 冒烟钩子：按全书虚拟坐标 g 跳转（滚动条拖拽/直达章）。
        if (std::filesystem::exists(dir + "sr_test_jump.txt")) {
            std::string token;
            { std::ifstream f(dir + "sr_test_jump.txt"); f >> token; }
            std::filesystem::remove(dir + "sr_test_jump.txt", hookEc);
            seg_reset();
            const bool percent = !token.empty() && token.back() == '%';
            const double val = token.empty() ? 0.0
                : std::atof((percent ? token.substr(0, token.size() - 1) : token).c_str());
            if (percent) jump_to_ratio(val / 100.0);
            else jump_to_global(val);
            // 异步远跳：让 worker 回投/采纳在钩子内完成，便于无头断言（最多 ~5s）。
            for (int i = 0; i < 500 && pl_jump_pending() && wxTheApp; ++i) {
                wxTheApp->Yield(true);
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            // 比例校正可能在采纳回调内继续排队下一跳：等到稳定或尝试耗尽。
            for (int i = 0; i < 500 && (pl_jump_pending() || pl_jump_attempts() > 0) && wxTheApp; ++i) {
                const int before = pl_jump_attempts();
                wxTheApp->Yield(true);
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                if (pl_jump_attempts() == before && !pl_jump_pending()) break;
            }
            std::ofstream rf(dir + "sr_test_jump_done.txt", std::ios::trunc);
            if (rf) {
                rf << "spine=" << g_host.active->cur_spine
                   << " scroll=" << g_host.active->scroll_y
                   << " doc_h=" << g_host.active->doc_h
                   << " metrics=" << (book_metrics_active() ? 1 : 0)
                   << " total=" << g_host.active->bookMetrics.total()
                   << " prefix=" << g_host.active->bookMetrics.prefix(g_host.active->cur_spine)
                   << " height=" << g_host.active->bookMetrics.height(g_host.active->cur_spine)
                   << " state=" << static_cast<int>(
                       g_host.active->bookMetrics.chapter(g_host.active->cur_spine).state)
                   << " range=" << (g_host.vscroll ? g_host.vscroll->GetRange() : 0)
                   << " thumb=" << (g_host.vscroll ? g_host.vscroll->GetThumbPosition() : 0)
                   << " pending=" << (pl_jump_pending() ? 1 : 0)
                   << " uiL=" << ui_layout_count()
                   << " wkL=" << worker_layout_count()
                   << " faces=" << render::sdl_detail::face_registry_count()
                   << " font_add=" << (g_host.active->container ? g_host.active->container->font_add_calls() : -1)
                   << " font_sync=" << (g_host.active->container ? g_host.active->container->font_sync_calls() : -1)
                   << " font_pending=" << (g_host.active->container ? g_host.active->container->font_pending_count() : 0)
                   << " containers=" << (g_host.active->container ? g_host.active->container->container_count() : 0)
                   << " font_unique=" << (g_host.active->container ? g_host.active->container->font_unique_count() : 0)
                   << " font_reg_ms=" << (g_host.active->container ? g_host.active->container->font_register_ms() : -1)
                   << " font_sync_ms=" << (g_host.active->container ? g_host.active->container->font_sync_ms() : -1);
                seg_dump_all(rf);
                rf << "\n";
            }
        }
    }
    {
        // S5 导航一致性取证：任意入口（目录/搜索/百分比/滚动条）跳转后写一次。
        // 注意钩子名不能叫 sr_test_nav.txt —— 那个名字已被「书内链接导航」占用（L1-b）。
        // 所有位置字段取自导航单一出口（nav_global_now / nav_ratio_now），与状态栏
        // 百分比、滚动条滑块同源；target_* 是入口声明的目标锚点，err 即落点误差。
        if (std::filesystem::exists(dir + "sr_test_nav_probe.txt")) {
            std::filesystem::remove(dir + "sr_test_nav_probe.txt", hookEc);
            std::ofstream f(dir + "sr_test_nav_probe_dump.txt", std::ios::trunc);
            if (f) {
                TabState* a = g_host.active;
                const bool metrics = book_metrics_active();
                const double vh = static_cast<double>(viewport_h_doc());
                const double g = nav_global_now();
                const float ratio = nav_ratio_now();
                f << "spine=" << a->cur_spine
                  << " scroll=" << a->scroll_y
                  << " doc_h=" << a->doc_h
                  << " vh=" << vh
                  << " metrics=" << (metrics ? 1 : 0)
                  << " g=" << g
                  << " ratio=" << ratio
                  << " percent=" << (ratio * 100.0f)
                  << " target_valid=" << (a->navTargetValid ? 1 : 0)
                  << " target_spine=" << a->navTargetSpine
                  << " target_local=" << a->navTargetLocal
                  << " target_line_h=" << a->navTargetLineH
                  << " err=" << ((a->navTargetValid && a->navTargetSpine == a->cur_spine)
                                     ? static_cast<double>(a->scroll_y) - a->navTargetLocal
                                     : 0.0);
                int refineCalls = 0, refineHidden = 0, refineRan = 0, refineNewSkip = 0;
                double refineMax = 0.0;
                pl_jump_refine_stats(refineCalls, refineHidden, refineRan, refineMax,
                                     refineNewSkip);
                f << " refine_calls=" << refineCalls
                  << " refine_new_skip=" << refineNewSkip
                  << " refine_hidden=" << refineHidden
                  << " refine_ran=" << refineRan
                  << " refine_max_resid=" << refineMax;
                if (metrics) {
                    f << " total=" << a->bookMetrics.total()
                      << " maxG=" << flow::max_global(a->bookMetrics, vh)
                      << " prefix=" << a->bookMetrics.prefix(a->cur_spine)
                      << " height=" << a->bookMetrics.height(a->cur_spine);
                }
                f << "\n";
            }
        }
    }
    {
        // 冒烟钩子：合成左键点击文档中 href 含指定子串的链接（覆盖 litehtml 锚点
        // 点击 → 导航链路；回归“点击后跳转/不崩溃”）。结果写 sr_test_clicklink_done.txt。
        if (std::filesystem::exists(dir + "sr_test_clicklink.txt")) {
            std::string needle;
            { std::ifstream f(dir + "sr_test_clicklink.txt"); std::getline(f, needle); }
            std::filesystem::remove(dir + "sr_test_clicklink.txt", hookEc);
            if (!needle.empty() && g_host.active->doc && g_host.canvas) {
                litehtml::element::ptr hit;
                std::function<void(const litehtml::element::ptr&)> find =
                    [&](const litehtml::element::ptr& el) {
                    if (!el) return;
                    const char* href = el->get_attr("href");
                    if (!hit && href && std::string(href).find(needle) != std::string::npos)
                        hit = el;
                    for (const auto& c : el->children()) find(c);
                };
                find(g_host.active->doc->root());
                if (hit) {
                    // 内联 <a> 的 placement 可能为 0；取后代第一个有尺寸的盒子点击。
                    litehtml::element::ptr clickable = hit;
                    if (clickable->get_placement().width.value() <= 0 ||
                        clickable->get_placement().height.value() <= 0) {
                        std::function<litehtml::element::ptr(const litehtml::element::ptr&)> pick =
                            [&](const litehtml::element::ptr& el) -> litehtml::element::ptr {
                            if (!el) return nullptr;
                            const auto& r = el->get_placement();
                            if (r.width.value() > 0 && r.height.value() > 0) return el;
                            for (const auto& c : el->children())
                                if (auto p = pick(c)) return p;
                            return nullptr;
                        };
                        for (const auto& c : clickable->children())
                            if (auto p = pick(c)) { clickable = p; break; }
                    }
                    const litehtml::position pos = clickable->get_placement();
                    const sel::ViewMapping vm = current_view_mapping();
                    const sel::Point cp = sel::doc_to_client(pos.x + pos.width / 2,
                                                             pos.y + pos.height / 2, vm);
                    const wxPoint at(static_cast<int>(cp.x), static_cast<int>(cp.y));
                    wxMouseEvent mv(wxEVT_MOTION); mv.SetPosition(at);
                    g_host.canvas->GetEventHandler()->ProcessEvent(mv);
                    wxMouseEvent down(wxEVT_LEFT_DOWN); down.SetPosition(at);
                    g_host.canvas->GetEventHandler()->ProcessEvent(down);
                    wxMouseEvent up(wxEVT_LEFT_UP); up.SetPosition(at);
                    g_host.canvas->GetEventHandler()->ProcessEvent(up);
                    std::ofstream rf(dir + "sr_test_clicklink_done.txt", std::ios::trunc);
                    if (rf) rf << "href=" << (hit->get_attr("href") ? hit->get_attr("href") : "")
                               << "\n";
                } else {
                    std::ofstream rf(dir + "sr_test_clicklink_done.txt", std::ios::trunc);
                    if (rf) rf << "no-hit\n";
                }
            }
        }
    }
    {
        // P2 判据钩子：按住拖到视口下边缘外，验证边缘自动滚动让选区继续增长。
        // 文件格式：x1 y1 x2 y2 hold_ms
        //   按下 (x1,y1) → 移到 (x2,y2)（落在视口下方 24 DIP 边带内）→ 保持按键 yield hold_ms
        //   → 抬起。dump 写 scroll_y 变化、scroll_ticks、选区字节区间与长度。
        if (std::filesystem::exists(dir + "sr_test_selhold.txt")) {
            float x1 = 0, y1 = 0, x2 = 0, y2 = 0;
            int holdMs = 800;
            {
                std::ifstream f(dir + "sr_test_selhold.txt");
                if (f) f >> x1 >> y1 >> x2 >> y2 >> holdMs;
            }
            std::filesystem::remove(dir + "sr_test_selhold.txt", hookEc);
            if (g_host.canvas) {
                auto* h = g_host.canvas->GetEventHandler();
                const float scroll0 = g_host.active->scroll_y;
                const unsigned long long ticks0 = g_host.active->selScrollTicks;
                wxMouseEvent down(wxEVT_LEFT_DOWN);
                down.SetPosition(wxPoint(static_cast<int>(x1), static_cast<int>(y1)));
                down.m_leftDown = true;
                h->ProcessEvent(down);
                wxMouseEvent mv(wxEVT_MOTION);
                mv.SetPosition(wxPoint(static_cast<int>(x2), static_cast<int>(y2)));
                mv.m_leftDown = true;
                h->ProcessEvent(mv);
                const std::size_t selAfterMove = g_host.active->textSel.end;
                const int holdSteps = std::max(1, holdMs / 20);
                for (int i = 0; i < holdSteps; ++i) {
                    wxTheApp->Yield(true);
                    wxMilliSleep(20);
                }
                const std::size_t selAfterHold = g_host.active->textSel.end;
                wxMouseEvent up(wxEVT_LEFT_UP);
                up.SetPosition(wxPoint(static_cast<int>(x2), static_cast<int>(y2)));
                h->ProcessEvent(up);
                std::ofstream rf(dir + "sr_test_selhold_dump.txt", std::ios::trunc);
                if (rf)
                    rf << "scroll0=" << scroll0 << " scroll1=" << g_host.active->scroll_y
                       << " ticks=" << (g_host.active->selScrollTicks - ticks0)
                       << " sel_begin=" << g_host.active->textSel.begin
                       << " sel_end=" << g_host.active->textSel.end
                       << " sel_after_move=" << selAfterMove
                       << " sel_after_hold=" << selAfterHold
                       << " textlen=" << g_host.active->textIndex.text.size()
                       << " grew=" << (selAfterHold > selAfterMove ? 1 : 0) << std::endl;
            }
        }
    }
    {
        // P1 判据钩子：同一选区状态下「band 增量重绘」与「整帧重绘」的合成帧必须逐字节相同。
        // 文件格式：x1 y1 x2 y2 [name]
        //   1) 先整场景画一帧，保证 baseFrame 有效（band 的源像素）
        //   2) 合成选区并置 selDragging（band 只在拖拽快速路径里生效）→ 走 band 路径画一帧，
        //      导出 displayFrame → <dir>/../shots/<name>_band.png
        //   3) 把绘制范围复位成整帧（sceneDirty=true），同一状态再画一帧 → <name>_full.png
        //   4) dump 写 band/full 帧计数与 band 面积，防止「其实没重绘」的假绿
        if (std::filesystem::exists(dir + "sr_test_selband.txt")) {
            float x1 = 0, y1 = 0, x2 = 0, y2 = 0;
            std::string name = "selband";
            {
                std::ifstream f(dir + "sr_test_selband.txt");
                if (f) {
                    f >> x1 >> y1 >> x2 >> y2;
                    if (!(f >> name)) name = "selband";
                }
            }
            std::filesystem::remove(dir + "sr_test_selband.txt", hookEc);
            std::string d = dir;
            while (!d.empty() && (d.back() == '/' || d.back() == '\\')) d.pop_back();
            const std::string shotDir = fs_parent_u8(d) + "/shots/";
            std::string shotErr;
            const bool dirReady = ensure_shot_dir(shotDir + name + "_band.png", shotErr);
            bool bandOk = false, fullOk = false;
            const unsigned long long band0 = g_host.active->selBandFrames;
            const unsigned long long full0 = g_host.active->selFullFrames;
            if (g_host.canvas) {
                // 1) 整场景帧
                invalidate_base_frame();
                g_host.canvas->Refresh(false);
                wxTheApp->Yield(true);
                g_host.canvas->Update();
                wxTheApp->Yield(true);
                // 2) 用真实鼠标事件驱动一次拖动 —— 走生产路径（selection_set_from_points +
                //    refresh_selection_region 写 band 范围），不在钩子里复刻生产逻辑。
                {
                    auto* h = g_host.canvas->GetEventHandler();
                    wxMouseEvent down(wxEVT_LEFT_DOWN);
                    down.SetPosition(wxPoint(static_cast<int>(x1), static_cast<int>(y1)));
                    down.m_leftDown = true;
                    h->ProcessEvent(down);
                    wxMouseEvent mv(wxEVT_MOTION);
                    mv.SetPosition(wxPoint(static_cast<int>(x2), static_cast<int>(y2)));
                    mv.m_leftDown = true;
                    h->ProcessEvent(mv);
                }
                g_host.canvas->Refresh(false);
                wxTheApp->Yield(true);
                g_host.canvas->Update();
                wxTheApp->Yield(true);
                const SelPaintScope scope = g_host.active->selPaintScope;
                const float scrollAtBand = g_host.active->scroll_y;
                const bool armableAtBand = g_host.active->selBandArmable;
                if (dirReady && g_host.active->displayFrame.Ok())
                    bandOk = g_host.active->displayFrame.SaveFile(
                        wxString::FromUTF8((shotDir + name + "_band.png").c_str()),
                        wxBITMAP_TYPE_PNG);
                // 3) 同状态整帧重绘
                g_host.active->selPaintScope = SelPaintScope{};
                g_host.canvas->Refresh(false);
                wxTheApp->Yield(true);
                g_host.canvas->Update();
                wxTheApp->Yield(true);
                const float scrollAtFull = g_host.active->scroll_y;
                if (dirReady && g_host.active->displayFrame.Ok())
                    fullOk = g_host.active->displayFrame.SaveFile(
                        wxString::FromUTF8((shotDir + name + "_full.png").c_str()),
                        wxBITMAP_TYPE_PNG);
                {
                    auto* h = g_host.canvas->GetEventHandler();
                    wxMouseEvent up(wxEVT_LEFT_UP);
                    up.SetPosition(wxPoint(static_cast<int>(x2), static_cast<int>(y2)));
                    h->ProcessEvent(up);
                }
                const wxSize cs = g_host.canvas->GetClientSize();
                const double dsf = static_cast<double>(plat::ui_scale_factor());
                std::ofstream rf(dir + "sr_test_selband_dump.txt", std::ios::trunc);
                if (rf)
                    rf << "band_ok=" << (bandOk ? 1 : 0) << " full_ok=" << (fullOk ? 1 : 0)
                       << " band_frames=" << (g_host.active->selBandFrames - band0)
                       << " full_frames=" << (g_host.active->selFullFrames - full0)
                       << " band_px=" << ((scope.x1 - scope.x0) * (scope.y1 - scope.y0))
                       << " canvas_px=" << (cs.GetWidth() * cs.GetHeight())
                       << " scope_band=" << (scope.band ? 1 : 0)
                       << " scope_dirty=" << (scope.sceneDirty ? 1 : 0)
                       << " band_rect=" << scope.x0 << "," << scope.y0 << ","
                       << scope.x1 << "," << scope.y1
                       << " dsf=" << dsf
                       << " scroll_band=" << scrollAtBand
                       << " scroll_full=" << scrollAtFull
                       << " armable=" << (armableAtBand ? 1 : 0)
                       << " sel=" << g_host.active->textSel.begin << "-"
                       << g_host.active->textSel.end
                       << " band_file=" << shotDir + name + "_band.png"
                       << " full_file=" << shotDir + name + "_full.png" << std::endl;
            }
        }
    }
    {
        // 取证钩子：上游 litehtml 自带 word 选区（document::allow_selection）的「守卫必要性」对照。
        // 文件格式：on|off x1 y1 x2 y2 steps
        //   on  = 放开上游选区，并把按下/悬停(拖动)/抬起全转给 litehtml——模拟「将来某条路径把
        //         拖动中的鼠标移动也转发给上游」的情形：此时书的 CSS 里若有 ::selection，
        //         上游会把高亮画进正文栅格，与本应用的叠加式高亮叠成两层。
        //   off = 生产路径的守卫（建档时 allow_selection(false)）下做同样的转发。
        // 结果写 sr_test_litesel_dump.txt（选区字符数 + 首行文本），像素证据用离屏 target PNG。
        if (std::filesystem::exists(dir + "sr_test_litesel.txt")) {
            std::string mode = "off";
            float x1 = 0, y1 = 0, x2 = 0, y2 = 0;
            int steps = 6;
            {
                std::ifstream f(dir + "sr_test_litesel.txt");
                if (f) f >> mode >> x1 >> y1 >> x2 >> y2 >> steps;
            }
            std::filesystem::remove(dir + "sr_test_litesel.txt", hookEc);
            std::string selText;
            std::size_t selChars = 0;
            if (g_host.active->doc) {
                const auto noop = [](const litehtml::position&) {};
                litehtml::document::ptr doc = g_host.active->doc;
                doc->allow_selection(mode == "on");
                const auto to_doc = [](float cx, float cy) {
                    wxMouseEvent ev(wxEVT_MOTION);
                    ev.SetPosition(wxPoint(static_cast<int>(cx), static_cast<int>(cy)));
                    return doc_point_from_client(ev);
                };
                const sel::Point p1 = to_doc(x1, y1);
                const sel::Point p2 = to_doc(x2, y2);
                doc->on_mouse_over(p1.x, p1.y, x1, y1, noop);
                doc->on_lbutton_down(p1.x, p1.y, x1, y1, noop);
                for (int i = 1; i <= steps; ++i) {
                    const float t = static_cast<float>(i) / static_cast<float>(steps);
                    const float cx = x1 + (x2 - x1) * t;
                    const float cy = y1 + (y2 - y1) * t;
                    const sel::Point pi = to_doc(cx, cy);
                    doc->on_mouse_over(pi.x, pi.y, cx, cy, noop);
                }
                doc->on_lbutton_up(p2.x, p2.y, x2, y2, noop);
                selText = doc->get_selection();
                selChars = selText.size();
                doc->allow_selection(false);   // 取证完回到生产态
            }
            std::string escaped;
            for (char c : selText) {
                if (c == 10) escaped += "<LF>";
                else if (c == 13) escaped += "<CR>";
                else escaped += c;
            }
            if (escaped.size() > 120) escaped = escaped.substr(0, 120);
            std::ofstream rf(dir + "sr_test_litesel_dump.txt", std::ios::trunc);
            if (rf)
                rf << "mode=" << mode << " sel_chars=" << selChars << " text=[" << escaped << "]"
                   << std::endl;
        }
    }
    {
        // L1-b 冒烟钩子：合成选区（四个客户区逻辑坐标 x1 y1 x2 y2），供无头采帧验证高亮叠加。
        // 走与真实拖动相同的 selection_set_from_points（两端点各自字符级命中）。
        // 文件格式：x1 y1 x2 y2 [repaint=0|1]；repaint=1 时量一次「选区变化后的重绘 + 落屏」。
        // 结果写 sr_test_select_dump.txt（选区区间 / 矩形数 / 重绘 ms / 选区面积 / 选中文本）。
        if (std::filesystem::exists(dir + "sr_test_select.txt")) {
            float x1 = 0, y1 = 0, x2 = 0, y2 = 0;
            int repaint = 0;
            {
                std::ifstream f(dir + "sr_test_select.txt");
                if (f) f >> x1 >> y1 >> x2 >> y2 >> repaint;
            }
            std::filesystem::remove(dir + "sr_test_select.txt", hookEc);
            sel::ViewMapping vm = current_view_mapping();
            const sel::Point a = sel::client_to_doc(x1, y1, vm);
            const sel::Point b = sel::client_to_doc(x2, y2, vm);
            clear_selection();
            g_host.active->selection.begin(a);
            g_host.active->selection.update(b);
            g_host.active->selection.end();
            selection_set_from_points(a.x, a.y, b.x, b.y);
            const auto t0 = std::chrono::steady_clock::now();
            if (g_host.canvas) g_host.canvas->Refresh(false);
            if (repaint && g_host.canvas) {
                g_host.canvas->Update();
                wxTheApp->Yield(true);
            }
            const double repaintMs = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - t0).count();
            const std::string selText = extract_selection_text();
            const std::vector<sel::Rect> rects = selection_hit_rects();
            double area = 0.0;
            for (const sel::Rect& r : rects) area += static_cast<double>(r.w) * r.h;
            const wxSize cs = g_host.canvas ? g_host.canvas->GetClientSize() : wxSize(1, 1);
            std::ofstream rf(dir + "sr_test_select_dump.txt", std::ios::trunc);
            if (rf) {
                rf << "begin=" << g_host.active->textSel.begin
                   << " end=" << g_host.active->textSel.end
                   << " valid=" << (g_host.active->textSel.valid ? 1 : 0)
                   << " rects=" << rects.size() << " repaint=" << repaint
                   << " repaint_ms=" << repaintMs
                   << " client=" << cs.GetWidth() << "x" << cs.GetHeight()
                   << " sel_area_dip2=" << area
                   << " textlen=" << selText.size() << std::endl;
                rf << "text=[" << selText << "]" << std::endl;
            }
        }
    }
    {
        // 竖排命中取证：把客户区坐标喂给真实命中入口，落列/字形/源字节偏移。
        // 文件格式：x y（客户区像素）
        if (std::filesystem::exists(dir + "sr_test_hit.txt")) {
            float x = 0, y = 0;
            { std::ifstream f(dir + "sr_test_hit.txt"); if (f) f >> x >> y; }
            std::filesystem::remove(dir + "sr_test_hit.txt", hookEc);
            vertical::Hit hit;
            const bool ok = vertical_hit_client(x, y, hit);
            std::string text;
            if (ok && hit.source_offset < g_host.active->chapterPlain.size()) {
                // 取该偏移处的一个 UTF-8 字符，便于断言「命中的就是那个字」。
                const std::string& plain = g_host.active->chapterPlain;
                std::size_t len = 1;
                const unsigned char b = static_cast<unsigned char>(plain[hit.source_offset]);
                if ((b & 0xE0) == 0xC0) len = 2;
                else if ((b & 0xF0) == 0xE0) len = 3;
                else if ((b & 0xF8) == 0xF0) len = 4;
                text = plain.substr(hit.source_offset, len);
            }
            std::ofstream rf(dir + "sr_test_hit_dump.txt", std::ios::trunc);
            if (rf) {
                rf << "ok=" << (ok ? 1 : 0)
                   << " column=" << hit.column
                   << " glyph=" << hit.glyph
                   << " offset=" << hit.source_offset
                   << " ch=[" << text << "]"
                   << " vw=" << g_host.active->verticalContentW;
            }
        }
    }
    {
        // 竖排几何自检（真机钩子）：把 layout 里每一列的若干横向位置映射回客户区，
    {
        // window resize probe: sr_test_resize.txt (width height, DIP) -> sr_test_resize_done.txt.
        // The status-bar chapter-name cap must be checked at two widths (1024 / 1600);
        // there was no resize entry point before this hook.
        if (std::filesystem::exists(dir + "sr_test_resize.txt")) {
            int w = 0, h = 0;
            {
                std::ifstream f(dir + "sr_test_resize.txt");
                if (f) f >> w >> h;
            }
            std::filesystem::remove(dir + "sr_test_resize.txt", hookEc);
            std::ofstream rf(dir + "sr_test_resize_done.txt", std::ios::trunc);
            // \u8d70\u5230\u9876\u5c42\uff1a\u753b\u5e03\u7684\u76f4\u63a5\u7236\u7a97\u53e3\u4e0d\u662f frame\uff0c\u53ea\u8c03\u5b83\u4f1a\u8ba9\u72b6\u6001\u680f\u4ecd\u505c\u5728\u539f\u5bbd
            // \uff082026-12-22 \u5b9e\u6d4b\uff1a\u8bf7 1600 \u65f6 canvas=1584x900 \u4f46\u72b6\u6001\u680f sz_x \u4ecd\u4e3a 1024\uff09\u3002
            wxWindow* top = g_host.canvas ? g_host.canvas : nullptr;
            while (top && top->GetParent()) top = top->GetParent();
            if (top && w > 200 && h > 200) {
                top->SetClientSize(w, h);
                if (wxTheApp) wxTheApp->Yield(true);
            }
            const wxSize cs = g_host.canvas ? g_host.canvas->GetClientSize() : wxSize(0, 0);
            if (rf) rf << "ok=" << ((top && w > 200) ? 1 : 0) << " req=" << w << "x" << h
                       << " canvas=" << cs.GetWidth() << "x" << cs.GetHeight() << "\n";
        }
    }
        // 再喂回**真实命中入口** vertical_hit_client，断言「第 i 列的点必须命中第 i 列」。
        // 绘制与命中消费同一份 VerticalLayout 时逐列为真；一旦有人再引入第二份列几何，
        // 这里立刻出现 MISMATCH（旧实现真机表现：绘制列距 37.4 px、命中列距约 30 px，
        // 右侧 14% 点击全落到第 0 列，而单测因为两边共用一份 Metrics 全绿）。
        // 文件：sr_test_vert_probe.txt（内容任意）→ sr_test_vert_probe_dump.txt
        if (std::filesystem::exists(dir + "sr_test_vert_probe.txt")) {
            std::filesystem::remove(dir + "sr_test_vert_probe.txt", hookEc);
            std::ofstream rf(dir + "sr_test_vert_probe_dump.txt", std::ios::trunc);
            const reading::VerticalLayout& layout = g_host.active->verticalLayout;
            const sel::ViewMapping vm = current_view_mapping();
            const float margin = g_host.active->verticalMargin;
            int checks = 0;
            int bad = 0;
            if (rf) {
                rf << "axis=" << (vm.axis == sel::Axis::Vertical ? "vertical" : "horizontal")
                   << " columns=" << layout.columns.size()
                   << " colw=" << layout.column_width
                   << " margin=" << margin
                   << " vw=" << g_host.active->verticalContentW << "\n";
                for (std::size_t i = 0; i < layout.columns.size(); ++i) {
                    const reading::VerticalColumn& col = layout.columns[i];
                    if (col.glyphs.empty()) continue;
                    const float gy = col.glyphs[0].y + col.glyphs[0].dy + 1.0f;
                    // 列内三个横向位置：左 1/4、中心、右 3/4，都必须落在本列
                    const float xs[3] = { col.x + layout.column_width * 0.25f,
                                          col.x + layout.column_width * 0.5f,
                                          col.x + layout.column_width * 0.9f };
                    for (int k = 0; k < 3; ++k) {
                        const sel::Point cp = doc_point_to_client(xs[k], gy + margin);
                        vertical::Hit hit;
                        const bool found = vertical_hit_client(cp.x, cp.y, hit);
                        ++checks;
                        const bool ok = found && hit.column == static_cast<int>(i);
                        if (!ok) ++bad;
                        if (k == 1 || !ok) {
                            rf << "col" << i << " at" << k << " docx=" << xs[k]
                               << " client=(" << cp.x << "," << cp.y << ")"
                               << " hit=" << (found ? hit.column : -1)
                               << " glyph=" << (found ? hit.glyph : -1)
                               << (ok ? " ok" : " MISMATCH") << "\n";
                        }
                    }
                }
                rf << "summary checks=" << checks << " bad=" << bad
                   << (checks == 0 ? " EMPTY-NO-CHECK"
                                      : (bad == 0 ? " ALLCOL-OK" : " COL-MISMATCH")) << "\n";
                // 逐列自反（上面那段）只能证明「layout ↔ 映射 ↔ column_at」自洽，它是恒等式：
                // 两边都出自同一份 ViewMapping，绘制若与映射错开它看不出来（2026-12-21 实测：
                // 全 858 列 bad=0 的同时，整页被右移 offset_x_doc，本章开头 3 列画在窗口外）。
                // 所以再断言一条**跨来源**不变量：第一页该可见的列必须真的落在画布矩形内。
                const int canvasW = g_host.canvas ? g_host.canvas->GetClientSize().GetWidth() : 0;
                const float pitch = layout.columns.size() >= 2
                    ? layout.columns[0].x - layout.columns[1].x : layout.column_width;
                const float pageW = vertical_page_width();
                const int pageCols = pitch > 0.5f
                    ? std::max(1, static_cast<int>(pageW / pitch + 0.5f)) : 0;
                int fit_bad = 0;
                float first_client = 0.0f, last_client = 0.0f;
                for (int i = 0; i < pageCols && i < static_cast<int>(layout.columns.size()); ++i) {
                    const sel::Point cp = doc_point_to_client(
                        layout.columns[static_cast<std::size_t>(i)].x, 0.0f);
                    if (i == 0) first_client = cp.x;
                    last_client = cp.x;
                    if (cp.x < 0.0f || cp.x > static_cast<float>(canvasW)) ++fit_bad;
                }
                rf << "pagefit cols=" << pageCols << " canvasW=" << canvasW
                   << " pageW=" << pageW << " pitch=" << pitch
                   << " first_client_x=" << first_client
                   << " last_client_x=" << last_client
                   << " bad=" << fit_bad
                   << (pageCols == 0 ? " PAGE-EMPTY"
                                        : (fit_bad == 0 ? " PAGE-INSIDE" : " PAGE-OVERFLOW")) << "\n";
                // 上面这条 `pagefit` 量的是**文档前 pageCols 列**，只在 scroll=0 成立：
                // 竖排进格（verticalScrollX>0）后前几列已被滚出左边界，它必然报 PAGE-OVERFLOW
                // （2026-12-22 实测：同章 +1 页后 bad=11，而画布有墨、列距 46 未变）。
                // 正确不变量：当前版心盒对应的那几列必须整列落在画布内；盒在文档坐标是
                // [-scroll, pageW-scroll]（与 colalign 同源），必须按 scroll 偏移后再判。
                const float scroll_fit = vertical_offset_x();
                const float fit_box_l = doc_point_to_client(-scroll_fit, 0.0f).x;
                const float fit_box_r = doc_point_to_client(pageW - scroll_fit, 0.0f).x;
                int fitv_bad = 0;
                int fitv_cols = 0;
                if (fit_box_l < -0.5f || fit_box_r > static_cast<float>(canvasW) + 0.5f) ++fitv_bad;
                for (const auto& colv : layout.columns) {
                    const float c_l = doc_point_to_client(colv.x, 0.0f).x;
                    const float c_r = doc_point_to_client(
                        colv.x + static_cast<float>(g_cfg.font_size), 0.0f).x;
                    if (!(c_r > fit_box_l + 0.5f && c_l < fit_box_r - 0.5f)) continue;
                    ++fitv_cols;
                    if (c_l < -0.5f || c_r > static_cast<float>(canvasW) + 0.5f) ++fitv_bad;
                }
                rf << "pagefit_v scroll=" << scroll_fit << " box=[" << fit_box_l << ","
                   << fit_box_r << "] canvasW=" << canvasW << " cols=" << fitv_cols
                   << " bad=" << fitv_bad
                   << (fitv_cols == 0 ? " PAGEV-EMPTY"
                                      : (fitv_bad == 0 ? " PAGEV-INSIDE" : " PAGEV-OUTSIDE"))
                   << "\n";
                // 列格自检（跨来源）：一页必须是**整数列**，且页内不许出现半截列。
                // 门限量的是「字形盒相对版心盒」的位置：枚举列用 layout，版心盒宽来自
                // vertical_page_columns × vertical_pitch（不经过 column_at，也不经过命中）。
                const float pitch2 = vertical_pitch();
                const int page_cols = vertical_page_columns(vertical_page_width());
                const float page_w2 = static_cast<float>(page_cols) * pitch2;
                const float ink_w2 = static_cast<float>(g_cfg.font_size);
                // 版心盒在文档坐标里是 [−scroll, pageW−scroll]（屏幕上固定），
                // 不能用 doc 0 / pageW（那两者会随滚动一起漂，数字看着像几千）。
                const float scroll_now = vertical_offset_x();
                const float box_l = doc_point_to_client(-scroll_now, 0.0f).x;
                const float box_r = doc_point_to_client(page_w2 - scroll_now, 0.0f).x;
                int visible_cols = 0;
                int straddle = 0;
                for (const auto& col2 : layout.columns) {
                    const float ink_l = doc_point_to_client(col2.x, 0.0f).x;
                    const float ink_r = doc_point_to_client(col2.x + ink_w2, 0.0f).x;
                    if (!(ink_r > box_l + 0.5f && ink_l < box_r - 0.5f)) continue;   // 不在页内
                    ++visible_cols;
                    if (ink_l < box_l - 0.5f || ink_r > box_r + 0.5f) ++straddle;
                }
                const bool integral = pitch2 > 0.5f &&
                    std::fabs(page_w2 / pitch2 - static_cast<float>(page_cols)) < 1.0e-3f;
                rf << "colalign pitch=" << pitch2 << " pageCols=" << page_cols
                   << " pageW=" << page_w2 << " box=[" << box_l << "," << box_r << "]"
                   << " scroll=" << g_host.active->verticalScrollX
                   << " pan=" << g_host.active->verticalPanX
                   << " visible_cols=" << visible_cols << " straddle=" << straddle
                   << (integral && straddle == 0 && visible_cols > 0 ? " ALIGNED" : " COL-STADDLE")
                   << "\n";
            }
        }
    }
    {
        // 单击取证：合成真实 wx 鼠标事件（down → up），走与用户完全相同的绑定链路
        //（含 4px 拖动阈值、选区清除、链接命中、页族书点击翻页判定）。
        // 文件格式：x y（客户区像素）
        if (std::filesystem::exists(dir + "sr_test_click.txt")) {
            float x = 0, y = 0;
            { std::ifstream f(dir + "sr_test_click.txt"); if (f) f >> x >> y; }
            std::filesystem::remove(dir + "sr_test_click.txt", hookEc);
            if (g_host.canvas) {
                auto* h = g_host.canvas->GetEventHandler();
                const wxPoint at(static_cast<int>(x), static_cast<int>(y));
                wxMouseEvent down(wxEVT_LEFT_DOWN);
                down.SetPosition(at);
                down.m_leftDown = true;
                h->ProcessEvent(down);
                wxMouseEvent up(wxEVT_LEFT_UP);
                up.SetPosition(at);
                h->ProcessEvent(up);
            }
        }
    }
    {
        // 拖动全生命周期取证：合成真实 wx 鼠标事件（down → motion×N → up），
        // 走与用户完全相同的绑定链路（含 click/drag 阈值判定）。
        // 文件格式：x1 y1 x2 y2 steps [paint=0|1]
        //   paint=1 时每步给一次 Yield，让该步的 Refresh 真的落到一帧上——此时 step ms
        //   含「命中解算 + 重绘 + 落屏」，即用户拖动时的每步成本（默认 0 = 只测解算）。
        // 结果写 sr_test_drag_dump.txt（每步 ms + 选区字节区间），供基线 p50/p99 计算。
        if (std::filesystem::exists(dir + "sr_test_drag.txt")) {
            float x1 = 0, y1 = 0, x2 = 0, y2 = 0;
            int steps = 8;
            int paintYield = 0;
            {
                std::ifstream f(dir + "sr_test_drag.txt");
                if (f) f >> x1 >> y1 >> x2 >> y2 >> steps >> paintYield;
            }
            std::filesystem::remove(dir + "sr_test_drag.txt", hookEc);
            std::vector<double> stepMs;
            const auto ms_since = [](std::chrono::steady_clock::time_point t0) {
                return std::chrono::duration<double, std::milli>(
                           std::chrono::steady_clock::now() - t0).count();
            };
            if (g_host.canvas && steps > 0) {
                auto* h = g_host.canvas->GetEventHandler();
                wxMouseEvent down(wxEVT_LEFT_DOWN);
                down.SetPosition(wxPoint(static_cast<int>(x1), static_cast<int>(y1)));
                down.m_leftDown = true;
                h->ProcessEvent(down);
                if (paintYield) wxTheApp->Yield(true);
                for (int i = 1; i <= steps; ++i) {
                    const auto t0 = std::chrono::steady_clock::now();
                    const float t = static_cast<float>(i) / static_cast<float>(steps);
                    wxMouseEvent mv(wxEVT_MOTION);
                    mv.SetPosition(wxPoint(static_cast<int>(x1 + (x2 - x1) * t),
                                           static_cast<int>(y1 + (y2 - y1) * t)));
                    mv.m_leftDown = true;
                    h->ProcessEvent(mv);
                    if (paintYield) wxTheApp->Yield(true);
                    stepMs.push_back(ms_since(t0));
                }
                wxMouseEvent up(wxEVT_LEFT_UP);
                up.SetPosition(wxPoint(static_cast<int>(x2), static_cast<int>(y2)));
                h->ProcessEvent(up);
                if (paintYield) wxTheApp->Yield(true);
            }
            std::ofstream rf(dir + "sr_test_drag_dump.txt", std::ios::trunc);
            if (rf) {
                rf << "steps=" << stepMs.size() << " paint=" << paintYield
                   << " flushes=" << g_host.active->selFlushCount
                   << " scroll_ticks=" << g_host.active->selScrollTicks
                   << " sel_begin=" << g_host.active->textSel.begin
                   << " sel_end=" << g_host.active->textSel.end
                   << " sel_valid=" << (g_host.active->textSel.valid ? 1 : 0)
                   << " textlen=" << extract_selection_text().size() << std::endl;
                for (std::size_t i = 0; i < stepMs.size(); ++i)
                    rf << "step=" << i << " ms=" << stepMs[i] << std::endl;
            }
        }
    }
    {
        // 双击取证：合成 wxEVT_LEFT_DCLICK（词选择走与用户相同的绑定链路）。
        // 文件格式：x y
        if (std::filesystem::exists(dir + "sr_test_dclick.txt")) {
            float x = 0, y = 0;
            { std::ifstream f(dir + "sr_test_dclick.txt"); if (f) f >> x >> y; }
            std::filesystem::remove(dir + "sr_test_dclick.txt", hookEc);
            if (g_host.canvas) {
                wxMouseEvent dc(wxEVT_LEFT_DCLICK);
                dc.SetPosition(wxPoint(static_cast<int>(x), static_cast<int>(y)));
                dc.m_leftDown = true;
                g_host.canvas->GetEventHandler()->ProcessEvent(dc);
            }
        }
    }
    {
        // 取证钩子：在画布中心投递右键事件，弹起上下文菜单（与用户右键同一绑定链路）。
        if (std::filesystem::exists(dir + "sr_test_rightclick.txt")) {
            std::filesystem::remove(dir + "sr_test_rightclick.txt", hookEc);
            if (g_host.canvas) {
                wxMouseEvent ev(wxEVT_RIGHT_DOWN);
                const int cw = g_host.canvas->GetClientSize().x;
                const int ch = g_host.canvas->GetClientSize().y;
                ev.SetPosition(wxPoint(std::max(20, cw / 2), std::max(20, ch / 2)));
                g_host.canvas->GetEventHandler()->ProcessEvent(ev);
                // 右键菜单也是自绘弹层：同样只能从它自己的 client DC 合成取证。
                wxTheApp->Yield(true);
                const std::string shot = dir + "ctx_menu.png";
                const bool ok = uimenu::save_probe(shot.c_str());
                std::ofstream rf(dir + "sr_test_rightclick_result.txt", std::ios::trunc);
                rf << "opened=" << (uimenu_test_popup(false) ? 1 : 0)
                   << " png=" << (ok ? 1 : 0) << "\n";
                rf.flush();
                uimenu::close_all();
            }
        }
    }
    {
        // 文本索引取证：dump 扁平章节索引的项表（字节区间 / 类型 / 盒 / 字体 / 文本），
        // 供字符级选择命中与复制的逐项核对。
        if (std::filesystem::exists(dir + "sr_test_textindex.txt")) {
            std::filesystem::remove(dir + "sr_test_textindex.txt", hookEc);
            ensure_text_index();
            const ChapterTextIndex& ix = g_host.active->textIndex;
            std::ofstream f(dir + "sr_textindex_dump.txt", std::ios::binary);
            if (f) {
                f << "items=" << ix.item_count() << " bytes=" << ix.text.size()
                  << " ready=" << (ix.ready ? 1 : 0) << "\n";
                for (std::size_t i = 0; i < ix.item_count(); ++i) {
                    const std::uint32_t b0 = ix.item_begin[i], b1 = ix.item_end(i);
                    f << i << '\t' << b0 << '\t' << b1 << '\t'
                      << static_cast<int>(ix.item_kind[i]) << '\t'
                      << ix.bx[i] << '\t' << ix.by[i] << '\t' << ix.bw[i] << '\t' << ix.bh[i]
                      << '\t' << (ix.item_font[i] ? 1 : 0) << '\t';
                    for (std::uint32_t k = b0; k < b1; ++k) {
                        const unsigned char c = static_cast<unsigned char>(ix.text[k]);
                        if (c == '\n') f << "\\n";
                        else if (c == '\t') f << "\\t";
                        else f << static_cast<char>(c);
                    }
                    f << '\n';
                }
            }
        }
    }
    {
        // L1-b 冒烟钩子：触发复制并把选区文本落盘，供逐字一致断言。
        if (std::filesystem::exists(dir + "sr_test_copy.txt")) {
            std::filesystem::remove(dir + "sr_test_copy.txt", hookEc);
            copy_selection_impl();
            FILE* fp = plat::fopen_utf8(dir + "sr_test_copied.txt", "wb");
            if (fp) {
                std::fwrite(g_host.active->copiedText.data(), 1, g_host.active->copiedText.size(), fp);
                std::fclose(fp);
            }
        }
    }
    // 注：sr_test_scroll.txt 的唯一处理器在上方（步数 + 每步 dy）。这里曾有一个只读
    // 单个 dy 的重复处理器，既永远拿不到文件，又让「只写一个数字」的含义在两次排查里
    // 被解释成两种东西（D5 误报即由此而来），已删除。
    {
        // B 平滑滚动取证：写目标像素步进（滚轮增量口径），动画在 16ms 定时器上推进；
        // 收敛后写 done 供脚本截图（armed 标记区分“未请求”与“已落定”）。
        if (std::filesystem::exists(dir + "sr_test_wheel.txt")) {
            int dy = 0;
            { std::ifstream f(dir + "sr_test_wheel.txt"); if (f) f >> dy; }
            std::filesystem::remove(dir + "sr_test_wheel.txt", hookEc);
            std::filesystem::remove(dir + "sr_test_wheel_done.txt", hookEc);
            { std::ofstream af(dir + "sr_test_wheel_armed.txt", std::ios::trunc); }
            wheel_step(dy);   // 与真机滚轮同一出口：分页/FXL 翻页语义可被钩子覆盖
        }
        // SIMP-34 F3：构造「动画 active 但节拍已消失」，断言滚轮仍能推进（退化路径）。
        if (std::filesystem::exists(dir + "sr_test_stall_tick.txt")) {
            std::filesystem::remove(dir + "sr_test_stall_tick.txt", hookEc);
            extern void smooth_scroll_stall_for_test();
            smooth_scroll_stall_for_test();
            std::ofstream rf(dir + "sr_test_stall_tick_done.txt", std::ios::trunc);
            if (rf) rf << "stalled=1\n";
        }
        if (!g_host.smoothScroll.active &&
            std::filesystem::exists(dir + "sr_test_wheel_armed.txt")) {
            std::filesystem::remove(dir + "sr_test_wheel_armed.txt", hookEc);
            std::ofstream rf(dir + "sr_test_wheel_done.txt", std::ios::trunc);
            if (rf) rf << "scroll_y=" << (g_host.active ? g_host.active->scroll_y : -1.0f) << "\n";
        }
    }
    {
        // 取证钩子：翻页 delta（与 PgUp/PgDn/分页滚轮同一 page_delta 链路）。
        if (std::filesystem::exists(dir + "sr_test_page.txt")) {
            int delta = 0;
            { std::ifstream f(dir + "sr_test_page.txt"); if (f) f >> delta; }
            std::filesystem::remove(dir + "sr_test_page.txt", hookEc);
            std::filesystem::remove(dir + "sr_test_page_done.txt", hookEc);
            // armed/done 成对落盘：翻页类断言过去只能靠「spine 变了没」反推，
            // 钩子没被消费时与「翻了但没动」不可区分（同类假绿的第七个实例）。
            { std::ofstream af(dir + "sr_test_page_armed.txt", std::ios::trunc);
              if (af) af << "delta=" << delta << "\n";
            }
            const int spineBefore = g_host.active ? g_host.active->cur_spine : -1;
            const float scrollBefore = g_host.active ? g_host.active->scroll_y : -1.0f;
            page_delta(delta);
            if (g_host.canvas) g_host.canvas->Refresh(false);
            std::ofstream rf(dir + "sr_test_page_done.txt", std::ios::trunc);
            if (rf) {
                rf << "delta=" << delta
                   << " spine_before=" << spineBefore
                   << " spine_after=" << (g_host.active ? g_host.active->cur_spine : -1)
                   << " scroll_before=" << scrollBefore
                   << " scroll_after=" << (g_host.active ? g_host.active->scroll_y : -1.0f)
                   << " paged=" << (pg_is_paged() ? 1 : 0) << "\n";
            }
        }
    }
    {
        // 取证钩子：横向平移版心像素（与中键拖动/Shift+滚轮同一 pan_x_by 入口）。
        if (std::filesystem::exists(dir + "sr_test_pan.txt")) {
            float physPx = 0.0f;
            { std::ifstream f(dir + "sr_test_pan.txt"); if (f) f >> physPx; }
            std::filesystem::remove(dir + "sr_test_pan.txt", hookEc);
            pan_x_by(physPx);
        }
    }
    {
        // G6/G7 冒烟钩子：F6 双页总开关（与菜单同一 toggle 链路）。
        if (std::filesystem::exists(dir + "sr_test_two_page.txt")) {
            std::filesystem::remove(dir + "sr_test_two_page.txt", hookEc);
            reading_toggle_two_page();
            if (g_host.canvas) g_host.canvas->Refresh(false);
        }
    }
    {
        // D5 无头钩子：连续滚动(0)/分页(1) 模式切换，走与菜单 Ctrl+P 同一命令链路。
        int targetMode = -1;
        if (std::filesystem::exists(dir + "sr_test_pagemode.txt")) {
            { std::ifstream f(dir + "sr_test_pagemode.txt"); if (f) f >> targetMode; }
            std::filesystem::remove(dir + "sr_test_pagemode.txt", hookEc);
            if (targetMode >= 0 && g_cfg.page_mode != targetMode)
                cmds::execute(cmds::Cmd::ViewPaged);
        }
        // 分页设计 B：continuous 正交轴无头钩子（0=分页 / 1=连续），
        // 走与菜单 5135 / Ctrl+K 同一 setter 链路，供端到端像素取证。
        int targetContinuous = -1;
        if (std::filesystem::exists(dir + "sr_test_continuous.txt")) {
            { std::ifstream f(dir + "sr_test_continuous.txt"); if (f) f >> targetContinuous; }
            std::filesystem::remove(dir + "sr_test_continuous.txt", hookEc);
            if (targetContinuous >= 0) reading_set_continuous(targetContinuous != 0);
        }
    }
    {
        // G7 冒烟钩子：回主页（清书/选区/扫描，验证无残留位图）。
        if (std::filesystem::exists(dir + "sr_test_home.txt")) {
            std::filesystem::remove(dir + "sr_test_home.txt", hookEc);
            show_homepage();
        }
    }
    {
        // G7 冒烟钩子：F5 FXL 双页联动开关。
        if (std::filesystem::exists(dir + "sr_test_fxl_dual.txt")) {
            std::filesystem::remove(dir + "sr_test_fxl_dual.txt", hookEc);
            reading_toggle_fxl_dual();
            if (g_host.canvas) g_host.canvas->Refresh(false);
        }
    }
    {
        // 取证钩子：缩放倍率因子（与滚轮缩放同一 zoom_delta 链路）。
        if (std::filesystem::exists(dir + "sr_test_zoom.txt")) {
            float factor = 1.0f;
            { std::ifstream f(dir + "sr_test_zoom.txt"); if (f) f >> factor; }
            std::filesystem::remove(dir + "sr_test_zoom.txt", hookEc);
            if (factor > 0.0f) zoom_delta(factor);
            if (g_host.canvas) g_host.canvas->Refresh(false);
        }
    }
    {
        // 目录取证钩子：转储目录模型（depth|spine|label 每行一项），
        // 验证页族书（DjVu NAVM / PDF 书签 / 漫画标题）目录构建与跳转映射。
        if (std::filesystem::exists(dir + "sr_test_toc.txt")) {
            std::filesystem::remove(dir + "sr_test_toc.txt", hookEc);
            std::ofstream f(dir + "sr_test_toc_dump.txt");
            if (f && g_host.toc) {
                const toc_model::Model& m = g_host.toc->GetModel();
                for (const auto& n : m.nodes)
                    f << n.depth << "|" << n.spine << "|" << n.label << "\n";
                f << "nodes=" << m.nodes.size()
                  << " roots=" << m.roots.size()
                  << " spineFirst=" << m.spineFirst.size() << "\n";
            }
        }
    }
    {
        // v7 取证钩子：目录内过滤。文件首行 = 过滤串（空行 = 清空过滤）。
        // 走真实输入路径（1px 承接器 → on_change → SetFilter），因此同时验证
        // 承接器与过滤模型两条链。结果写 sr_test_toc_filter_result.txt。
        if (std::filesystem::exists(dir + "sr_test_toc_filter.txt")) {
            std::string query;
            { std::ifstream f(dir + "sr_test_toc_filter.txt"); std::getline(f, query); }
            std::filesystem::remove(dir + "sr_test_toc_filter.txt", hookEc);
            while (!query.empty() && (query.back() == '\r' || query.back() == '\n'))
                query.pop_back();
            std::ofstream rf(dir + "sr_test_toc_filter_result.txt", std::ios::trunc);
            if (rf && g_host.toc) {
                const int rowsBefore = g_host.toc->RowCount();
                const int topBefore = g_host.toc->ScrollTop();
                const std::string filterBefore = g_host.toc->GetFilter();
                g_host.toc->SetFilterText(query);
                if (wxTheApp) wxTheApp->Yield(true);   // 过滤会重绘：让一帧走过去
                const toc_model::Model& m = g_host.toc->GetModel();
                rf << "query=" << query << " filter=" << g_host.toc->GetFilter()
                   << " matches=" << g_host.toc->FilterMatches()
                   << " kept=" << g_host.toc->FilterKept()
                   << " rows=" << g_host.toc->RowCount()
                   << " nodes=" << m.nodes.size()
                   << " top=" << g_host.toc->ScrollTop() << " top_before=" << topBefore
                   << " rows_before=" << rowsBefore
                   << " filter_before_empty=" << (filterBefore.empty() ? 1 : 0)
                   << " sel=" << g_host.toc->SelectedNode() << "\n";
                // 过滤后的前 12 行（判据要「目标项在列表里可见」，所以逐行给标签）。
                const int n = std::min(12, g_host.toc->RowCount());
                for (int i = 0; i < n; ++i) {
                    const int node = g_host.toc->NodeAtRow(i);
                    if (node >= 0 && node < static_cast<int>(m.nodes.size()))
                        rf << "row" << i << "|" << node << "|" << m.nodes[static_cast<size_t>(node)].label
                           << "\n";
                }
                rf.flush();
            }
        }
    }
    {
        // B3 冒烟钩子：按标题子串点击目录项，验证同章多条目落到真实锚点。
        // 目录栏点击热区取证：每行 `row=<可见行号> x=<客户区 DIP>`，
        // y 由行顶 + 行高/2 算出，派发真实的 LEFT_DOWN/LEFT_UP（与鼠标路径同一个 OnDown）。
        // 每步记录 rows/sel/spine 的变化，用于「右列折叠 / 标题导航 / 最右空白不折叠」三条判据。
        if (std::filesystem::exists(dir + "sr_test_toc_clickxy.txt")) {
            std::vector<std::string> lines;
            {
                std::ifstream f(dir + "sr_test_toc_clickxy.txt");
                std::string line;
                while (std::getline(f, line)) {
                    while (!line.empty() && (line.back() == '\r' || line.back() == '\n' ||
                                             line.back() == ' '))
                        line.pop_back();
                    if (!line.empty()) lines.push_back(line);
                }
            }
            std::filesystem::remove(dir + "sr_test_toc_clickxy.txt", hookEc);
            std::ofstream rf(dir + "sr_test_toc_clickxy_result.txt", std::ios::trunc);
            if (rf) {
                const int w = g_host.toc ? g_host.toc->GetClientSize().x : 0;
                rf << "toc=" << (g_host.toc ? 1 : 0) << " w=" << w
                   << " zone=" << (g_host.toc ? g_host.toc->TriColLeftForProbe() : -1)
                   << " zone_w=" << (g_host.toc ? g_host.toc->TriZoneWForProbe() : 0)
                   << " box_w=" << (g_host.toc ? g_host.toc->TriBoxWForProbe() : 0) << "\n";
                int step = 0;
                for (const std::string& ln : lines) {
                    int row = -1;
                    int cx = -1;
                    {
                        const size_t rp = ln.find("row=");
                        const size_t xp = ln.find("x=");
                        if (rp != std::string::npos) row = std::atoi(ln.c_str() + rp + 4);
                        if (xp != std::string::npos) cx = std::atoi(ln.c_str() + xp + 2);
                    }
                    if (!g_host.toc || row < 0 || row >= g_host.toc->RowCount() || cx < 0) {
                        rf << "step" << step << " skipped=1 line=" << ln << "\n";
                        rf.flush();
                        ++step;
                        continue;
                    }
                    const int node = g_host.toc->RowNode(row);
                    const int cy = g_host.toc->RowTopForProbe(row) +
                                   g_host.toc->RowHeightForProbe(row) / 2;
                    const int rowsBefore = g_host.toc->RowCount();
                    const int selBefore = g_host.toc->SelectedNode();
                    const int spineBefore = g_host.active ? g_host.active->cur_spine : -1;
                    auto* handler = g_host.toc->GetEventHandler();
                    wxMouseEvent down(wxEVT_LEFT_DOWN);
                    down.SetPosition(wxPoint(cx, cy));
                    down.m_leftDown = true;
                    handler->ProcessEvent(down);
                    wxMouseEvent up(wxEVT_LEFT_UP);
                    up.SetPosition(wxPoint(cx, cy));
                    handler->ProcessEvent(up);
                    for (int i = 0; i < 40 && wxTheApp; ++i) wxTheApp->Yield(true);
                    rf << "step" << step << " row=" << row << " node=" << node
                       << " x=" << cx << " y=" << cy
                       << " rows=" << rowsBefore << "->" << g_host.toc->RowCount()
                       << " sel=" << selBefore << "->" << g_host.toc->SelectedNode()
                       << " spine=" << spineBefore << "->"
                       << (g_host.active ? g_host.active->cur_spine : -1) << "\n";
                    rf.flush();
                    ++step;
                }
                rf << "done=1\n";
                rf.flush();
            }
        }
        if (std::filesystem::exists(dir + "sr_test_toc_click.txt")) {
            std::string needle;
            { std::ifstream f(dir + "sr_test_toc_click.txt"); std::getline(f, needle); }
            while (!needle.empty() && (needle.back() == '\r' || needle.back() == '\n'))
                needle.pop_back();
            std::filesystem::remove(dir + "sr_test_toc_click.txt", hookEc);
            std::ofstream rf(dir + "sr_test_toc_click_result.txt", std::ios::trunc);
            int matched = 0;
            if (g_host.toc && !needle.empty()) {
                const toc_model::Model& m = g_host.toc->GetModel();
                int found = -1;
                for (size_t i = 0; i < m.nodes.size(); ++i) {
                    if (m.nodes[i].note) continue;
                    if (m.nodes[i].label.find(needle) != std::string::npos) {
                        found = static_cast<int>(i);
                        break;
                    }
                }
                if (found >= 0) {
                    matched = 1;
                    g_host.toc->SetSelectedNode(found, true);
                    if (g_host.toc->OnActivate) g_host.toc->OnActivate(found);
                    // 连续模式走 worker 采纳：等 pendingFragment 落地再取证。
                    for (int i = 0;
                         i < 300 && !g_host.active->pendingFragment.empty() && wxTheApp; ++i) {
                        wxTheApp->Yield(true);
                        std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    }
                }
            }
            if (rf)
                rf << "matched=" << matched
                   << " spine=" << g_host.active->cur_spine
                   << " scroll=" << g_host.active->scroll_y
                   << " doc_h=" << g_host.active->doc_h << "\n";
        }
    }
    {
        // 取证钩子：转储状态栏显隐判定与标签内容（诊断状态栏/页码不可见）。
        // 本块是 `sr_test_status.txt` 的**唯一**消费者：两区布局取证（缺陷②：章名压页码）
        // 并入这里一次输出，`layout=[...]`。两处消费同一个请求文件会让后一处永远读不到
        // 请求（`test_open_budget_ratio` 靠 `book=1` 判「书开了」，缺字段就被判成打不开）。
        if (std::filesystem::exists(dir + "sr_test_status.txt")) {
            std::filesystem::remove(dir + "sr_test_status.txt", hookEc);
            std::ofstream f(dir + "sr_test_status_dump.txt");
            if (f) {
                // 本 dump 是**实时采样**（下面各字段在写文件这一刻重新取值），
                // 但文件会原地覆盖：读端若在上一轮请求之后读到旧文件，是看不出区别的。
                // 因此首行给一个只增的采样序号：断言侧必须等到 seq 变大，
                // 否则「读到旧文件」与「动作没生效」不可区分（今晚多处假绿的共同形态）。
                static std::atomic<unsigned long long> dumpSeq{ 0 };
                f << "# sample=live seq=" << ++dumpSeq << " at_ms="
                  << std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::steady_clock::now().time_since_epoch())
                         .count()
                  << "\n";
                int zoomCalls = 0;
                long long zoomTotalUs = 0, zoomMaxUs = 0;
                zoom_perf_stats(zoomCalls, zoomTotalUs, zoomMaxUs);
                // 两区布局取证要当前帧的绘制结果：先刷新一帧再读诊断串。
                if (g_host.statusRow) {
                    g_host.statusRow->Refresh(false);
                    g_host.statusRow->Update();
                }
                f << "displayStatusBar=" << g_cfg.displayStatusBar
                  << " anyField=" << statusbar_any_field_visible()
                  << " rowShown=" << (g_host.statusRow ? g_host.statusRow->IsShown() : -1)
                  << " chapter=[" << (g_host.statusRow ? g_host.statusRow->ChapterText() : std::string()) << "]"
                  << " meta=[" << (g_host.statusRow ? g_host.statusRow->MetaText() : std::string()) << "]"
                  // 两区布局：sz_x / chap_w / chap_shown_w / min_meta_w / meta_w /
                  // chap_x..meta_x / overlap 全在这一串里（见 StatusBarView::LastDiag）。
                  << " layout=[" << (g_host.statusRow ? g_host.statusRow->LastDiag() : std::string("no_status_row")) << "]"
                  << " doc_h=" << g_host.active->doc_h
                  << " spine=" << g_host.active->cur_spine
                  << " uiL=" << ui_layout_count()
                  << " wkL=" << worker_layout_count()
                  << " plDocs=" << static_cast<int>(g_prelaidDocs.size())
                  << " pageMode=" << g_cfg.page_mode
                  << " layoutMode=" << g_host.active->viewPrefs.layout_mode   // A5：页布局四模式 0..3
                  << " two_page=" << g_host.active->viewPrefs.two_page
                  << " fxl_dual=" << g_host.active->viewPrefs.fxl_dual
                  << " vertical=" << g_host.active->viewPrefs.vertical
                  << " vertFont=" << g_host.active->verticalFont
                  << " book=" << (g_host.active->book ? 1 : 0)
                  << " paged=" << (g_host.active->book ? g_host.active->book->is_paged() : -1)
                  << " fxl=" << (g_host.active->book ? g_host.active->book->is_fxl() : -1)
                  << " flowActive=" << reading_flow_spread_active()
                  << " comicActive=" << reading_comic_spread_active()
                  << " fxlActive=" << reading_fxl_spread_active()
                  << " layoutW=" << (g_host.active->container ? g_host.active->container->layout_width() : -1)
                  << " canvasW=" << (g_host.canvas ? g_host.canvas->GetClientSize().GetWidth() : -1)
                  << " availW=" << static_cast<int>(viewport_w_doc())
                  << " offX=" << static_cast<int>(g_host.active->offset_x_doc)
                  << " zoom=" << g_host.active->zoom
                  << " vhDoc=" << viewport_h_doc()
                  << " pgCur=" << (pg_is_paged() ? pg_current_page() : -1)
                  << " pgTotal=" << [&] {
                         int a = 0, b = 0, tp = 0;
                         if (status_page_span(a, b, tp)) return tp;   // 与状态栏同一出口
                         return pg_is_paged() ? pg_page_count() : -1;
                     }()
                  << " pgFlow=" << (pg_is_paged() ? pg_page_count() : -1)   // 横排分页器口径（诊断用）
                  << " pgNo=" << current_page_number()
                  << " vertPage=" << (reading_vertical_active() ? vertical_page_index() + 1 : -1)
                  << " vertTotal=" << (reading_vertical_active() ? vertical_page_count() : -1)
                  << " vertScroll=" << g_host.active->verticalScrollX
                  << " vertPan=" << g_host.active->verticalPanX
                  << " pgSpan=[" << [&] {
                         int a = 0, b = 0, t = 0;
                         if (!status_page_span(a, b, t)) return std::string("-");
                         return std::to_string(a) + "-" + std::to_string(b) + "/" + std::to_string(t);
                     }() << "]"
                  << " enc=[" << (g_host.active->book ? status_text_encoding(*g_host.active->book) : std::string()) << "]"
                  << " continuous=" << (continuous_active() ? 1 : 0)
                  << " singleGeom=" << (single_page_geometry_active() ? 1 : 0)
                  << " offY=" << g_host.active->offset_y_doc
                  << " contNextSpine=" << g_host.active->contNextSpine
                  << " contNextH=" << g_host.active->contNextHeight
                  << " maxScroll=" << std::max(0.0f, g_host.active->doc_h - viewport_h_doc())
                  << " scrollY=" << g_host.active->scroll_y
                  << " zoomCalls=" << zoomCalls
                  << " zoomAvgUs=" << (zoomCalls ? zoomTotalUs / zoomCalls : 0)
                  << " zoomMaxUs=" << zoomMaxUs
                  << " themeMode=" << g_cfg.theme_mode << " themeId=" << g_cfg.theme_id
                  << " curId=" << theme::id()
                  << " cbg=[" << g_cfg.custom_bg << "] cfg=[" << g_cfg.custom_fg
                  << "] cac=[" << g_cfg.custom_accent << "]"
                  << " dataDir=[" << resolve_data_dir()
                  << "] dataDirCfg=[" << g_cfg.data_dir << "]";
            }
            // D2：最近面包屑尾部，核查缩放 burst 期间是否出现文档重建（render crumb）。
            {
                auto ring = obs::crumb_snapshot();
                std::ofstream cf(dir + "sr_test_crumbs.txt");
                for (const auto& l : ring) cf << l << '\n';
            }
        }
    }
    {
        // 设置变更耗时分解：落盘 / 控件变更 / 延迟提交（含重排渲染）三段的实际毫秒数。
        if (std::filesystem::exists(dir + "sr_test_settings_perf.txt")) {
            std::filesystem::remove(dir + "sr_test_settings_perf.txt", hookEc);
            using Clock = std::chrono::steady_clock;
            auto ms = [](Clock::time_point a, Clock::time_point b) {
                return std::chrono::duration<double, std::milli>(b - a).count();
            };
            std::ofstream rf(dir + "sr_test_settings_perf_result.txt", std::ios::trunc);
            auto t = Clock::now();
            g_cfg.save_global(false);   // 现网：批末尾轻量落盘（只写 TOML）
            const double saveMs = ms(t, Clock::now());
            t = Clock::now();
            g_cfg.save_global(true);    // 完整落盘（含 State.db 标签/目录；仅关窗/退出）
            const double saveFullMs = ms(t, Clock::now());
            t = Clock::now();
            ui_portable::on_settings_control_change("tooltipCtrlHover", true);
            const double toggleMs = ms(t, Clock::now());
            t = Clock::now();
            ui_portable::apply_settings_pending(false);   // 非重排项不应走到这里（仅对照）
            const double renderMs = ms(t, Clock::now());
            t = Clock::now();
            ui_portable::on_settings_control_change("enableCSS", false);
            const double toggleCssMs = ms(t, Clock::now());
            t = Clock::now();
            ui_portable::apply_settings_pending(false);
            const double renderCssMs = ms(t, Clock::now());
            t = Clock::now();
            ui_portable::on_settings_control_change("tooltipCtrlHover", false);
            const double toggleBackMs = ms(t, Clock::now());
            rf << "save=" << saveMs << " saveFull=" << saveFullMs
               << " toggle=" << toggleMs << " render=" << renderMs
               << " toggleCss=" << toggleCssMs << " renderCss=" << renderCssMs
               << " toggleBack=" << toggleBackMs
               << " spine=" << (g_host.active ? g_host.active->cur_spine : -1)
               << " doc_h=" << (g_host.active ? g_host.active->doc_h : 0.0f)
               << " uiL=" << ui_layout_count() << "\n";
        }
    }
    {
        // 滚动帧耗时：每步 scroll_by + 一帧 Yield 的墙钟时间，统计超 16.7ms 的帧数。
        if (std::filesystem::exists(dir + "sr_test_scroll_frames.txt")) {
            int steps = 120, dy = 40;
            {
                std::ifstream f(dir + "sr_test_scroll_frames.txt");
                if (f) { f >> steps >> dy; }
            }
            std::filesystem::remove(dir + "sr_test_scroll_frames.txt", hookEc);
            using Clock = std::chrono::steady_clock;
            seg_reset();
            std::vector<double> frameMs;
            frameMs.reserve(static_cast<size_t>(std::max(0, steps)));
            double sumScroll = 0.0, sumYield = 0.0;
            std::vector<std::pair<double, int>> worst;
            // 逐帧落盘（长帧停顿专项）：汇总文件只留 p50/p95/max，归因需要每一帧的
            // 顺序 + 当时状态。每帧 flush，被强杀也不丢。
            std::ofstream ff(dir + "sr_test_scroll_frames_trace.txt", std::ios::trunc);
            int prevSpine = g_host.active ? g_host.active->cur_spine : -1;
            int prevUiL = ui_layout_count(), prevWkL = worker_layout_count();
            // 首绘长帧归因：把每帧的 paint 再拆出「字形栅格化」这一段（其余 = paint - raster）。
            // 计数器是进程级的、取走即清零，所以每帧先清空再读，得到的就是本帧增量；
            // worker 线程的栅格化也算在内（它若与 UI 抢 CPU，正好是要看的信号）。
            (void)render::sdl_detail::take_glyph_raster_stats();
            for (int i = 0; i < steps; ++i) {
                const auto t = Clock::now();
                scroll_by_impl(dy, true);   // 与平滑滚动 tick 同口径（light）
                const auto t1 = Clock::now();
                if (g_host.canvas && g_host.canvas->IsShownOnScreen())
                    g_host.canvas->Update();   // 同 on_scroll_anim_tick：立即出一帧
                else if (wxTheApp) wxTheApp->Yield(true);
                const auto t2 = Clock::now();
                sumScroll += std::chrono::duration<double, std::milli>(t1 - t).count();
                sumYield += std::chrono::duration<double, std::milli>(t2 - t1).count();
                const double fms = std::chrono::duration<double, std::milli>(t2 - t).count();
                frameMs.push_back(fms);
                if (fms > 16.7)
                    worst.emplace_back(fms, g_host.active ? g_host.active->cur_spine : -1);
                const render::sdl_detail::GlyphRasterStats rasterStats =
                    render::sdl_detail::take_glyph_raster_stats();
                if (ff) {
                    const int spine = g_host.active ? g_host.active->cur_spine : -1;
                    const int uiL = ui_layout_count(), wkL = worker_layout_count();
                    ff << "fr i=" << i
                       << " ms=" << fms
                       << " scroll_ms=" << std::chrono::duration<double, std::milli>(t1 - t).count()
                       << " paint_ms=" << std::chrono::duration<double, std::milli>(t2 - t1).count()
                       << " spine=" << spine
                       << " spine_changed=" << ((spine != prevSpine) ? 1 : 0)
                       << " uiL_d=" << (uiL - prevUiL)
                       << " wkL_d=" << (wkL - prevWkL)
                       << " pljump=" << (pl_jump_pending() ? 1 : 0)
                       << " raster_ms=" << rasterStats.ms
                       << " raster_n=" << rasterStats.count
                       << " inflight=" << static_cast<int>(g_prelaidRequested.size())
                       << " sh=" << g_host.active->scroll_y
                       << " docH=" << g_host.active->doc_h
                       << "\n";
                    ff.flush();
                    prevSpine = spine;
                    prevUiL = uiL;
                    prevWkL = wkL;
                }
            }
            std::sort(worst.begin(), worst.end(), [](const auto& a, const auto& b) {
                return a.first > b.first;
            });
            std::sort(frameMs.begin(), frameMs.end());
            double sum = 0.0;
            int over = 0;
            for (double v : frameMs) { sum += v; if (v > 16.7) ++over; }
            std::ofstream rf(dir + "sr_test_scroll_frames_done.txt", std::ios::trunc);
            if (rf) {
                rf << "steps=" << frameMs.size()
                   << " avg=" << (frameMs.empty() ? 0.0 : sum / frameMs.size())
                   << " p50=" << (frameMs.empty() ? 0.0 : frameMs[frameMs.size() / 2])
                   << " p95=" << (frameMs.empty() ? 0.0 : frameMs[frameMs.size() * 95 / 100])
                   << " max=" << (frameMs.empty() ? 0.0 : frameMs.back())
                   << " over16=" << over
                   << " avgScroll=" << (frameMs.empty() ? 0.0 : sumScroll / frameMs.size())
                   << " avgYield=" << (frameMs.empty() ? 0.0 : sumYield / frameMs.size())
                   << " worst=";
                for (std::size_t wi = 0; wi < worst.size() && wi < 6; ++wi)
                    rf << (wi ? "," : "") << worst[wi].first << "@s" << worst[wi].second;
                rf << " cont=" << (continuous_active() ? 1 : 0)
                   << " spine=" << g_host.active->cur_spine
                   << " doc_h=" << g_host.active->doc_h
                   << " n=" << (g_host.active->book
                       ? static_cast<int>(g_host.active->book->get_spine().size()) : 0);
                seg_dump_all(rf);
                rf << "\n";
            }
        }
    }
    {
        // 手势证明钩子：按手势串走「accel::table → 菜单 ID → 菜单事件」派发一次，
        // 断言「菜单上写的快捷键真的会触发那件事」——只回显一致不算数。
        // 输入：手势串（如 Ctrl+,）；输出：命中的菜单 ID 与设置窗是否真的打开。
        if (std::filesystem::exists(dir + "sr_test_gesture.txt")) {
            std::string gesture;
            { std::ifstream f(dir + "sr_test_gesture.txt"); std::getline(f, gesture); }
            std::filesystem::remove(dir + "sr_test_gesture.txt", hookEc);
            std::ofstream rf(dir + "sr_test_gesture_result.txt", std::ios::trunc);
            const int id = ui_portable::test_dispatch_gesture(gesture.c_str());
            wxTheApp->Yield(true);
            rf << "gesture=" << gesture << "\n"
               << "id=" << id << "\n"
               << "settings_open=" << (settings_win::is_open() ? 1 : 0) << "\n";
            rf.flush();
            if (settings_win::is_open()) settings_win::close();
            wxTheApp->Yield(true);
        }
    }
    {
        // 顶栏菜单切换回归钩子（切换时先显示新弹层再收旧弹层，顺序变化易回归）。
        // 输入：若干顶级索引，逐个 OpenMenu 模拟悬停切换，最后关闭。
        // 子菜单切换残影取证：打开顶级菜单 → 悬停 a 行（开子菜单）→ 悬停 b 行（换子菜单）
        // → 可选的 c 行。每一步都记「存活/可见弹层数」，这就是"同一时刻只有一个子菜单"的数值判据。
        if (std::filesystem::exists(dir + "sr_test_menu_switch.txt")) {
            int top = 0, a = -1, b = -1, c = -1;
            {
                std::ifstream f(dir + "sr_test_menu_switch.txt");
                std::string line;
                while (std::getline(f, line)) {
                    if (line.rfind("top=", 0) == 0) top = std::atoi(line.c_str() + 4);
                    else if (line.rfind("a=", 0) == 0) a = std::atoi(line.c_str() + 2);
                    else if (line.rfind("b=", 0) == 0) b = std::atoi(line.c_str() + 2);
                    else if (line.rfind("c=", 0) == 0) c = std::atoi(line.c_str() + 2);
                }
            }
            std::filesystem::remove(dir + "sr_test_menu_switch.txt", hookEc);
            std::ofstream rf(dir + "sr_test_menu_switch_result.txt", std::ios::trunc);
            UiMenuBar* bar = nullptr;
            std::function<void(wxWindow*)> find = [&](wxWindow* w) {
                if (bar || !w) return;
                for (wxWindow* ch : w->GetChildren()) {
                    if (auto* bb = dynamic_cast<UiMenuBar*>(ch)) { bar = bb; return; }
                    find(ch);
                }
            };
            if (g_host.statusRow) find(wxGetTopLevelParent(g_host.statusRow));
            // 「让出的区域真的被重画」的可核证据：数顶层窗口的 paint 次数。
            // 每次切换前后取差：>0 说明底层窗口确实重画了那块区域（不是靠假设）。
            static int s_framePaints = 0;
            static bool s_bound = false;
            if (g_host.statusRow && !s_bound) {
                if (wxWindow* top = wxGetTopLevelParent(g_host.statusRow)) {
                    top->Bind(wxEVT_PAINT, [](wxPaintEvent& e) {
                        ++s_framePaints;
                        // 本项目的 wx 兼容层没有 GetPaintRect / GetClippingBox / GetUpdateRegion，
                        // 所以只能数「重画发生了几次」；重画范围由 UiMenuBar 里那次
                        // Refresh(并集矩形) 保证（构造上覆盖旧矩形），这一点在报告里写清。
                        e.Skip();
                    });
                    s_bound = true;
                }
            }
            if (rf && bar) {
                bar->OpenMenu(top);
                wxTheApp->Yield(true);
                rf << "step=open " << uimenu::live_state();
                rf.flush();
                auto step = [&](const char* name, int row, int seq) {
                    if (row < 0) return;
                    const int paints0 = s_framePaints;
                    const wxRect oldRect = uimenu::last_switch_old();
                    const bool ok = uimenu::hover_root_row(row);
                    wxTheApp->Yield(true);
                    const wxRect oldNow = uimenu::last_switch_old();
                    const bool cover = (s_framePaints - paints0) > 0 && !oldNow.IsEmpty();
                    rf << "step=" << name << " row=" << row << " hover_ok=" << (ok ? 1 : 0)
                       << " frame_paints=" << (s_framePaints - paints0)
                       << " paint_cover_old=" << (cover ? 1 : 0)
                       << " "
                       << uimenu::live_state();
                    (void)oldRect;
                    const std::string png = dir + "menu_switch_" + std::to_string(seq) + ".png";
                    uimenu::save_probe(png.c_str());
                    rf.flush();
                };
                step("a", a, 1);
                step("b", b, 2);
                step("c", c, 3);
                rf << "done=1\n";
            } else if (rf) {
                rf << "bar=0\n";
            }
        }
        if (std::filesystem::exists(dir + "sr_test_menubar.txt")) {
            std::vector<int> idxs;
            {
                std::ifstream f(dir + "sr_test_menubar.txt");
                int v = -1;
                while (f >> v) idxs.push_back(v);
            }
            std::filesystem::remove(dir + "sr_test_menubar.txt", hookEc);
            std::ofstream rf(dir + "sr_test_menubar_result.txt", std::ios::trunc);
            UiMenuBar* bar = nullptr;
            std::function<void(wxWindow*)> find = [&](wxWindow* w) {
                if (bar || !w) return;
                for (wxWindow* c : w->GetChildren()) {
                    if (auto* b = dynamic_cast<UiMenuBar*>(c)) { bar = b; return; }
                    find(c);
                }
            };
            if (g_host.statusRow)
                find(wxGetTopLevelParent(g_host.statusRow));
            rf << "bar=" << (bar ? 1 : 0) << "\n";
            rf.flush();
            if (bar) {
                wxWindow* prev = nullptr;
                int step = 0;
                for (int idx : idxs) {
                    bar->OpenMenu(idx);
                    wxTheApp->Yield(true);
                    wxWindow* root = uimenu_test_popup(false);
                    // 顺手把这一层弹层存成 PNG：弹层是独立顶层窗口，本机桌面抓图
                    // 不可用，只能靠 uimenu::save_probe 从自己的 client DC 合成。
                    const std::string png = dir + "menu_popup_" + std::to_string(idx) + ".png";
                    const bool pngOk = root && uimenu::save_probe(png.c_str());
                    rf << "step" << step++ << " open=" << (bar->MenuOpen() ? 1 : 0)
                       << " root=" << (root ? 1 : 0)
                       << " changed=" << (root && root != prev ? 1 : 0)
                       << " png=" << (pngOk ? 1 : 0) << "\n";
                    rf.flush();
                    prev = root;
                }
                bar->CloseMenu();
                wxTheApp->Yield(true);
                rf << "closed=" << (bar->MenuOpen() ? 0 : 1)
                   << " root=" << (uimenu_test_popup(false) ? 1 : 0) << "\n";
            }
            rf << "done=1\n";
        }
    }
    {
        // 菜单树转储钩子：验证 wxMenuBar 模型完整性（子菜单条目不被丢失）。
        if (std::filesystem::exists(dir + "sr_test_menutree.txt")) {
            std::filesystem::remove(dir + "sr_test_menutree.txt", hookEc);
            std::ofstream rf(dir + "sr_test_menutree_result.txt", std::ios::trunc);
            wxMenuBar* mb = g_host.menubar;
            rf << "bar=" << (mb ? 1 : 0) << "\n";
            if (mb) {
                for (size_t i = 0; i < mb->GetMenuCount(); ++i) {
                    wxMenu* m = mb->GetMenu(i);
                    rf << "menu" << i << " " << mb->GetMenuLabelText(i).utf8_string()
                       << " items=" << (m ? static_cast<int>(m->GetMenuItemCount()) : -1) << "\n";
                    if (!m) continue;
                    for (wxMenuItemList::compatibility_iterator it = m->GetMenuItems().GetFirst();
                         it; it = it->GetNext()) {
                        wxMenuItem* item = it->GetData();
                        if (!item) continue;
                        rf << "  [" << item->GetId() << "] " << item->GetItemLabelText().utf8_string();
                        if (wxMenu* sub = item->GetSubMenu()) {
                            rf << " SUB(" << static_cast<int>(sub->GetMenuItemCount()) << ")";
                            for (wxMenuItemList::compatibility_iterator si = sub->GetMenuItems().GetFirst();
                                 si; si = si->GetNext()) {
                                wxMenuItem* s = si->GetData();
                                if (s) rf << " | " << s->GetItemLabelText().utf8_string();
                            }
                        }
                        rf << "\n";
                    }
                }
            }
            rf << "done=1\n";
        }
    }
    {
        // 状态栏右键菜单回归钩子：合成右键 → 按给定 DIP y 点击菜单行（行几何：
        // 上边距 3、行高 28、分隔 9），随后 Yield 让弹层/菜单真正析构。
        // 输入：rootY childY（-1 = 不点），如「54 -1」= 隐藏状态栏、「17 17」= 不显示页码。
        if (std::filesystem::exists(dir + "sr_test_statusmenu.txt")) {
            int rootY = 17, childY = -1;
            {
                std::ifstream f(dir + "sr_test_statusmenu.txt");
                if (f) f >> rootY >> childY;
            }
            std::filesystem::remove(dir + "sr_test_statusmenu.txt", hookEc);
            auto click_at = [](wxWindow* w, int yDip) {
                wxMouseEvent ev(wxEVT_LEFT_DOWN);
                ev.SetPosition(wxPoint(w->FromDIP(10), w->FromDIP(yDip)));
                w->GetEventHandler()->ProcessEvent(ev);
            };
            std::ofstream rf(dir + "sr_test_statusmenu_result.txt", std::ios::trunc);
            rf << "before=" << (g_cfg.status_item_visible("page") ? 1 : 0)
               << " barShown=" << (g_host.statusRow && g_host.statusRow->IsShown() ? 1 : 0)
               << "\n";
            rf.flush();
            if (g_host.statusRow) {
                wxContextMenuEvent ce(wxEVT_CONTEXT_MENU, g_host.statusRow->GetId(),
                                      wxGetMousePosition());
                const bool handled = g_host.statusRow->GetEventHandler()->ProcessEvent(ce);
                wxWindow* root = uimenu_test_popup(false);
                rf << "ctxProcessed=" << (handled ? 1 : 0) << " root=" << (root ? 1 : 0)
                   << "\n";
                rf.flush();
                if (root && rootY >= 0) {
                    click_at(root, rootY);   // 子菜单行会展开「字段」层
                    wxWindow* child = uimenu_test_popup(true);
                    rf << "child=" << (child && child != root ? 1 : 0) << "\n";
                    rf.flush();
                    if (child && child != root && childY >= 0) {
                        click_at(child, childY);   // 点击子菜单项
                        rf << "afterClick=ok\n";
                        rf.flush();
                    }
                }
                wxTheApp->Yield(true);
                rf << "afterYield=ok\n";
                rf.flush();
                if (uimenu_test_popup(false)) {   // 未点到关闭项时收尾，避免残留弹层
                    uimenu::close_all();
                    wxTheApp->Yield(true);
                }
            }
            rf << "after=" << (g_cfg.status_item_visible("page") ? 1 : 0)
               << " barShown=" << (g_host.statusRow && g_host.statusRow->IsShown() ? 1 : 0)
               << "\n";
            rf << "done=1\n";
        }
    }
    // 脚注就地预览验收脚本（见文件内 FootnoteScript 注释）。
    footnote_script_step(dir);
    imgview_script_step(dir);

    {
        // 脚注取证：首行 = 目标 id；序列化后的脚注 HTML 落 sr_test_note_dump.txt。
        if (std::filesystem::exists(dir + "sr_test_note.txt")) {
            std::string id;
            { std::ifstream f(dir + "sr_test_note.txt"); std::getline(f, id); }
            while (!id.empty() && (id.back() == '\r' || id.back() == '\n')) id.pop_back();
            std::filesystem::remove(dir + "sr_test_note.txt", hookEc);
            std::ofstream f(dir + "sr_test_note_dump.txt", std::ios::trunc);
            if (f) {
                const std::string html = (g_host.active->doc && !id.empty())
                    ? footnote::note_html_by_id(g_host.active->doc.get(), id) : std::string();
                f << "id=" << id << " len=" << html.size() << "\n" << html;
            }
        }
        // 脚注浮层冒烟：首行 = 目标 id；直接走展示链路（不依赖鼠标点击命中）。
        if (std::filesystem::exists(dir + "sr_test_note_popup.txt")) {
            std::string id;
            { std::ifstream f(dir + "sr_test_note_popup.txt"); std::getline(f, id); }
            while (!id.empty() && (id.back() == '\r' || id.back() == '\n')) id.pop_back();
            std::filesystem::remove(dir + "sr_test_note_popup.txt", hookEc);
            const std::string html = (g_host.active->doc && !id.empty())
                ? footnote::note_html_by_id(g_host.active->doc.get(), id) : std::string();
            if (!html.empty()) footnoteui::show(html, 420, 320, {}, g_host.canvas);
        }
    }
    {
        // 首页无头取证：离屏 Skia 缓冲落 PNG（非屏幕拷贝、无输入注入）。
        // 钩子文件首行 = 输出文件名（存 smoke/shots/）；另可转储合成后首页 HTML 做元素断言。
        // 画布兜底取证：不看书/主页状态，直接把当前 Skia 目标落 PNG。
        // 错误页像素级验收用——sr_test_reader_png 要求有书，主页 PNG 走离屏直绘，
        // 两者都覆盖不到「无书 + 有错误」的错误页。
        if (std::filesystem::exists(dir + "sr_test_canvas_png.txt")) {
            std::string name;
            {
                std::ifstream f(dir + "sr_test_canvas_png.txt");
                std::getline(f, name);
            }
            std::filesystem::remove(dir + "sr_test_canvas_png.txt", hookEc);
            while (!name.empty() && (name.back() == 13 || name.back() == 10)) name.pop_back();
            std::string d = dir;
            while (!d.empty() && (d.back() == '/' || d.back() == '\\')) d.pop_back();
            const std::string out = fs_parent_u8(d) + "/shots/" + name;
            std::string shotErr;
            const bool dirReady = ensure_shot_dir(out, shotErr);
            // 先强制重绘一帧：错误页/主页切换后画布可能还没重绘，此时离屏目标仍是上一态
            // （首次实测抓到全黑，因为主页已改为直绘 DC、目标缓冲保持空白）。
            if (g_host.canvas) {
                g_host.canvas->Refresh(false);
                if (wxTheApp) wxTheApp->Yield(true);
            }
            bool ok = dirReady && g_host.active->target && normalize_shot_name(name) &&
                      g_host.active->target->save_png(out);
            if (ok && !shot_written(out, shotErr)) ok = false;
            std::ofstream rd(dir + "sr_test_canvas_png_result.txt", std::ios::trunc);
            if (rd) {
                rd << "ok=" << (ok ? 1 : 0)
                   << " w=" << (g_host.active->target ? g_host.active->target->width() : 0)
                   << " h=" << (g_host.active->target ? g_host.active->target->height() : 0)
                   << " book=" << (g_host.active->book ? 1 : 0)
                   << " home=" << (g_host.active->homeActive ? 1 : 0)
                   << " err=" << (g_host.active->lastError.empty() ? 0 : 1)
                   << " shotErr=" << (ok ? std::string("-") : shotErr)
                   << " out=" << out;
            }
        }
        if (std::filesystem::exists(dir + "sr_test_home_png.txt")) {
            // 自绘主页取证：离屏位图直绘（非屏幕拷贝、无输入注入）。
            // 首行 = 输出文件名（存 smoke/shots/）；第二行可选“宽x高”（逻辑像素）。
            std::string name, geom;
            {
                std::ifstream f(dir + "sr_test_home_png.txt");
                std::getline(f, name);
                std::getline(f, geom);
            }
            std::filesystem::remove(dir + "sr_test_home_png.txt", hookEc);
            while (!name.empty() && (name.back() == 13 || name.back() == 10)) name.pop_back();
            while (!geom.empty() && (geom.back() == 13 || geom.back() == 10)) geom.pop_back();
            if (normalize_shot_name(name)) {
                int lw = 0, lh = 0;
                if (std::sscanf(geom.c_str(), "%dx%d", &lw, &lh) != 2 || lw <= 0 || lh <= 0) {
                    const wxSize cs = g_host.canvas ? g_host.canvas->GetClientSize()
                                                    : wxSize(1280, 800);
                    lw = std::max(1, cs.GetWidth());
                    lh = std::max(1, cs.GetHeight());
                }
                const double scale = g_host.canvas
                    ? static_cast<double>(g_host.canvas->GetContentScaleFactor()) : 1.0;
                const int pw = std::max(1, static_cast<int>(std::lround(lw * scale)));
                const int ph = std::max(1, static_cast<int>(std::lround(lh * scale)));
                std::string d = dir;
                while (!d.empty() && (d.back() == '/' || d.back() == '\\')) d.pop_back();
                const std::string out = fs_parent_u8(d) + "/shots/" + name;
                if (!home::panel().data().loaded) home::panel().SetData(home::load_data());
                bool ok = false;
                {
                    // 24 位位图：GDI 文本绘制不写 alpha，32 位存 PNG 会被透明通道吞掉。
                    wxBitmap bmp(pw, ph, 24);
                    if (bmp.IsOk()) {
                        wxMemoryDC mdc(bmp);
                        home::panel().Paint(mdc, wxRect(0, 0, pw, ph), 0.0f, scale);
                        mdc.SelectObject(wxNullBitmap);
                        wxImage img = bmp.ConvertToImage();
                        ok = img.IsOk() && img.SaveFile(wxString::FromUTF8(out.c_str()),
                                                        wxBITMAP_TYPE_PNG);
                    }
                }
                std::ofstream rd(dir + "sr_test_home_png_result.txt", std::ios::trunc);
                if (rd) {
                    rd << "ok=" << (ok ? 1 : 0) << " w=" << pw << " h=" << ph
                       << " scale=" << scale
                       << " content_h=" << home::panel().ContentHeight()
                       << " rows=" << home::panel().data().rows.size()
                       << " pct=" << home::panel().data().progressPct
                       << " out=" << out;
                }
            }
        }
        // 主页「改动前」成本量测：把已退役的 HTML 链（模板合成 → litehtml 建档/排版/
        // 绘制到目标）在同一进程内计时，用于与自绘首帧做同口径对比。只量不写盘、不改状态。
        if (std::filesystem::exists(dir + "sr_test_home_bench.txt")) {
            std::filesystem::remove(dir + "sr_test_home_bench.txt", hookEc);
            using clk = std::chrono::steady_clock;
            auto ms = [](clk::duration d) {
                return std::chrono::duration<double, std::milli>(d).count();
            };
            const auto t0 = clk::now();
            const std::string html = compose_homepage_html();
            const auto t1 = clk::now();
            double parseMs = -1.0, layoutMs = -1.0, drawMs = -1.0;
            double docH = 0.0;
            if (g_host.active->container) {
                const auto t2 = clk::now();
                auto probe = litehtml::document::createFromString(
                    { html.c_str(), litehtml::encoding::utf_8 },
                    g_host.active->container.get(), litehtml::master_css, std::string());
                const auto t3 = clk::now();
                parseMs = ms(t3 - t2);
                if (probe) {
                    probe->render(780);
                    const auto t4 = clk::now();
                    layoutMs = ms(t4 - t3);
                    docH = static_cast<double>(probe->height());
                    litehtml::position clip(0, 0, 1600, 1000);
                    probe->draw(0, 0, 0, &clip);
                    const auto t5 = clk::now();
                    drawMs = ms(t5 - t4);
                }
            }
            std::ofstream rf(dir + "sr_test_home_bench_result.txt", std::ios::trunc);
            if (rf) {
                rf << "html_bytes=" << html.size()
                   << " compose_ms=" << ms(t1 - t0)
                   << " parse_ms=" << parseMs
                   << " layout_ms=" << layoutMs
                   << " draw_ms=" << drawMs
                   << " doc_h=" << docH << std::endl;
            }
        }
        if (std::filesystem::exists(dir + "sr_test_home_html.txt")) {
            std::filesystem::remove(dir + "sr_test_home_html.txt", hookEc);
            std::ofstream f(dir + "sr_test_home_dump.html", std::ios::binary);
            if (f) { const std::string html = compose_homepage_html(); f.write(html.data(), static_cast<std::streamsize>(html.size())); }
        }
        // 设置页无头 dump：自绘页离屏渲染 PNG（不再产出 HTML）。
        if (std::filesystem::exists(dir + "sr_test_settings_html.txt")) {
            std::filesystem::remove(dir + "sr_test_settings_html.txt", hookEc);
            settings_win::render_page_png(dir + "sr_test_settings_dump.png", 0, 0);
        }
        // 设置页按页 dump（新增独立请求名，避免改动既有 sr_test_settings_html.txt 的语义）：
        // 首行 "page scroll"；输出 sr_test_settings_page.png。
        if (std::filesystem::exists(dir + "sr_test_settings_page.txt")) {
            int page = 0, scroll = 0;
            { std::ifstream f(dir + "sr_test_settings_page.txt"); f >> page >> scroll; }
            std::filesystem::remove(dir + "sr_test_settings_page.txt", hookEc);
            settings_win::render_page_png(dir + "sr_test_settings_page.png",
                                          std::clamp(scroll, 0, 20000),
                                          std::clamp(page, 0, 5));
        }
        // 合成结果取证：把顶层窗口表面（用户所见，含所有子窗底色）写成 PNG。
        // 首行 = 绝对输出路径。像素等价回归用：同一二进制跑 SR_PAINT_BGFILL=always / smart
        // 两个状态，逐字节比较必须相同。
        if (std::filesystem::exists(dir + "sr_test_win_png.txt")) {
            std::string out;
            { std::ifstream f(dir + "sr_test_win_png.txt"); std::getline(f, out); }
            while (!out.empty() && (out.back() == 0x0d || out.back() == 0x0a)) out.pop_back();
            std::filesystem::remove(dir + "sr_test_win_png.txt", hookEc);
            if (!out.empty()) {
                wxFrame* f = parent_frame();
                const bool ok = f && plat::dump_window_png(f, out);
                std::ofstream rd(dir + "sr_test_win_png_result.txt", std::ios::trunc);
                if (rd) rd << "ok=" << (ok ? 1 : 0) << " out=" << out << std::endl;
            }
        }
        // 阅读器正文无头取证：共享离屏 Skia 缓冲落 PNG（非屏幕拷贝、无输入注入）。
        // 钩子文件首行 = 输出文件名（存 smoke/shots/）；仅书已加载时出帧。
        if (std::filesystem::exists(dir + "sr_test_reader_png.txt")) {
            std::string name;
            { std::ifstream f(dir + "sr_test_reader_png.txt"); std::getline(f, name); }
            std::filesystem::remove(dir + "sr_test_reader_png.txt", hookEc);
            if (g_host.active->book && g_host.active->target && normalize_shot_name(name)) {
                while (!name.empty() && (name.back() == '\r' || name.back() == '\n')) name.pop_back();
                std::string d = dir;
                while (!d.empty() && (d.back() == '/' || d.back() == '\\')) d.pop_back();
                const std::string out = fs_parent_u8(d) + "/shots/" + name;
                std::string err;
                const bool dirReady = ensure_shot_dir(out, err);
                // 选区高亮在落屏帧（displayFrame）叠加，离屏 target 不含；
                // 有有效选区时把高亮混入 target 副本再落盘（取证与用户所见一致）。
                bool ok = false;
                std::ostringstream dbg;
                if ((text_selection_active() ||
                     (g_host.active->selection.valid && !g_host.active->selection.empty())) &&
                    !reading_comic_spread_active() && !reading_vertical_active()) {
                    const auto& rects = selection_hit_rects();
                    dbg << " tsa=" << (text_selection_active() ? 1 : 0)
                         << " n=" << rects.size()
                         << " b=" << g_host.active->textSel.begin
                         << " e=" << g_host.active->textSel.end
                         << " items=" << g_host.active->textIndex.item_count()
                         << " ixReady=" << (g_host.active->textIndex.ready ? 1 : 0);
                    for (const sel::Rect& r : rects)
                        dbg << " [" << r.x << "," << r.y << "," << r.w << "," << r.h << "]";
                    if (!rects.empty()) {
                        const theme::ThemeTokens& tk = theme::current();
                        const litehtml::web_color col(tk.selection_bg.r, tk.selection_bg.g,
                                                      tk.selection_bg.b, 96);
                        const sel::ViewMapping vm = current_view_mapping();
                        for (const sel::Rect& hit : rects) {
                            const sel::Point scr = g_host.active->selHitClientSpace
                                ? sel::Point{ hit.x, hit.y }
                                : sel::doc_to_client(hit.x, hit.y, vm);
                            const float s = g_host.active->selHitClientSpace ? 1.0f : vm.zoom;
                            g_host.active->target->fill_rect(scr.x, scr.y, hit.w * s, hit.h * s, col);
                        }
                    }
                }
                // 优先落屏帧（displayFrame = 用户所见窗口内容，含高亮叠加；高带缓存
                // 启用时离屏 target 保存的是整条带，不能代表窗口）。基帧无效时回落离屏缓冲。
                bool fromWindow = false;
                sync_display_frame(g_host.active);   // 条带滚动帧的显示镜像是懒拷贝
                const wxImage& win = g_host.active->displayFrame;
                if (dirReady) {
                    if (g_host.active->baseFrameValid && win.Ok() && win.GetData()) {
                        ok = win.SaveFile(wxString::FromUTF8(out), wxBITMAP_TYPE_PNG);
                        fromWindow = ok;
                        if (!ok) err = "window-save-failed";
                    }
                    if (!fromWindow) {
                        ok = g_host.active->target->save_png(out);
                        if (!ok) err = "target-save-failed";
                    }
                    if (ok && !shot_written(out, err)) ok = false;
                }
                std::ofstream rd(dir + "sr_test_reader_png_result.txt", std::ios::trunc);
                if (rd) {
                    rd << "ok=" << (ok ? 1 : 0)
                       << " src=" << (fromWindow ? "window" : "target")
                       << " w=" << (fromWindow ? win.GetWidth() : g_host.active->target->width())
                       << " h=" << (fromWindow ? win.GetHeight() : g_host.active->target->height())
                       << " out=" << out
                       << " err=" << (ok ? std::string("-") : err) << dbg.str();
                }
            }
        }
        // 目录栏无头取证：自绘列表可直接离屏重绘到内存 DC（跨平台，无 PrintWindow）。
        // 目录栏键盘导航取证：逐行送 ↑/↓/←/→/Home/End/Return 给目录视图，
        // 每步记录「选中节点 / 可见行数 / 当前 spine」，用来验证键盘上下移动、
        // 左右折叠展开与回车跳转（不依赖鼠标注入）。
        if (std::filesystem::exists(dir + "sr_test_toc_key.txt")) {
            std::vector<std::string> keys;
            {
                std::ifstream f(dir + "sr_test_toc_key.txt");
                std::string line;
                while (std::getline(f, line)) {
                    while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
                        line.pop_back();
                    if (!line.empty()) keys.push_back(line);
                }
            }
            std::filesystem::remove(dir + "sr_test_toc_key.txt", hookEc);
            std::ofstream rf(dir + "sr_test_toc_key_dump.txt", std::ios::trunc);
            if (rf) {
                rf << "toc=" << (g_host.toc ? 1 : 0)
                   << " rows=" << (g_host.toc ? g_host.toc->RowCount() : 0)
                   << " spine0=" << g_host.active->cur_spine << "\n";
                rf.flush();
            }
            if (g_host.toc) {
                g_host.toc->SetFocus();
                int step = 0;
                for (const std::string& k : keys) {
                    int code = WXK_NONE;
                    if (k == "up") code = WXK_UP;
                    else if (k == "down") code = WXK_DOWN;
                    else if (k == "left") code = WXK_LEFT;
                    else if (k == "right") code = WXK_RIGHT;
                    else if (k == "home") code = WXK_HOME;
                    else if (k == "end") code = WXK_END;
                    else if (k == "return") code = WXK_RETURN;
                    if (code == WXK_NONE) {
                        if (rf) {
                            rf << "step" << step << " key=" << k << " skipped=1\n";
                            rf.flush();
                        }
                        ++step;
                        continue;
                    }
                    wxKeyEvent ev(wxEVT_KEY_DOWN, code);
                    ev.SetEventObject(g_host.toc);
                    g_host.toc->ProcessEvent(ev);
                    if (wxTheApp) wxTheApp->Yield(true);
                    const int sel = g_host.toc->SelectedNode();
                    std::string label;
                    const toc_model::Model& m = g_host.toc->GetModel();
                    if (sel >= 0 && sel < static_cast<int>(m.nodes.size()))
                        label = m.nodes[static_cast<size_t>(sel)].label;
                    if (rf) {
                        rf << "step" << step << " key=" << k << " sel=" << sel
                           << " rows=" << g_host.toc->RowCount()
                           << " spine=" << g_host.active->cur_spine
                           << " label=" << label << "\n";
                        rf.flush();
                    }
                    ++step;
                }
                if (rf) {
                    rf << "done=1\n";
                    rf.flush();
                }
            }
        }
        {
            // 分层行高的命中反查验收：逐行中点/顶/底各查一次必须命中该行；
            // 首行写 collapse 时先折叠到卷，并断言当前章仍在视口内。
            if (std::filesystem::exists(dir + "sr_test_toc_hit.txt")) {
                std::string mode;
                { std::ifstream f(dir + "sr_test_toc_hit.txt"); std::getline(f, mode); }
                std::filesystem::remove(dir + "sr_test_toc_hit.txt", hookEc);
                while (!mode.empty() && (mode.back() == '\r' || mode.back() == ' ')) mode.pop_back();
                std::ofstream rf(dir + "sr_test_toc_hit_dump.txt", std::ios::trunc);
                if (rf) {
                    rf << "toc=" << (g_host.toc ? 1 : 0) << " mode=" << mode << "\n";
                    if (g_host.toc) {
                        // mode: 空 = 保持现状；collapse = 折叠到卷；expand = 全展开（深层行高可观测）。
                        if (mode == "expand") g_host.toc->ExpandAll();
                        rf << g_host.toc->VerifyRowHitTest(mode == "collapse") << "\n";
                    }
                    rf << "done=1\n";
                    rf.flush();
                }
            }
        }
        {
            // 悬浮覆盖层取证：选中第一个被截断的可见行（等同键盘选中触发展开），
            // 再把「行区 + 正文底 + 覆盖窗」合成成一张图，并跑两条判据。
            // 文件格式：单行输出名（.png）。
            // 悬浮闪烁根因取证：显示覆盖窗 → 光标是否落在窗内 → 离开事件是否立刻隐藏 →
            // 原地再来一次 motion 是否又显示。两个模式的数字用同一钩子取，可直接对照。
            if (std::filesystem::exists(dir + "sr_test_hover_loop.txt")) {
                std::filesystem::remove(dir + "sr_test_hover_loop.txt", hookEc);
                std::ofstream rf(dir + "sr_test_hover_loop_result.txt", std::ios::trunc);
                if (rf) {
                    rf << "toc=" << (g_host.toc ? 1 : 0);
                    if (g_host.toc) rf << " " << g_host.toc->ProbeHoverLoop();
                    rf << "\n";
                }
            }
            // 闪烁的逐帧证据：「闪」在单张图里不存在，必须看偏移序列与覆盖窗计数。
            // 请求内容：`row=<行> ms=<时长>`，结果按 30ms 采一次，写 offset/marquee_row/tip_visible。
            if (std::filesystem::exists(dir + "sr_test_hover_seq.txt")) {
                int row = 0;
                int durMs = 900;
                {
                    std::ifstream f(dir + "sr_test_hover_seq.txt");
                    std::string line;
                    while (std::getline(f, line)) {
                        if (line.rfind("row=", 0) == 0) row = std::atoi(line.c_str() + 4);
                        else if (line.rfind("ms=", 0) == 0) durMs = std::atoi(line.c_str() + 3);
                    }
                }
                std::filesystem::remove(dir + "sr_test_hover_seq.txt", hookEc);
                std::ofstream rf(dir + "sr_test_hover_seq_result.txt", std::ios::trunc);
                if (rf && g_host.toc) {
                    g_host.toc->StartMarqueeForProbe(row);
                    const int shows0 = g_host.toc->TipShowCount();
                    const int hides0 = g_host.toc->TipHideCount();
                    int prev = -1;
                    int backwards = 0;
                    int changes = 0;
                    rf << "row=" << row << " dur_ms=" << durMs << "\n";
                    for (int t = 0; t <= durMs; t += 30) {
                        const int off = g_host.toc->MarqueeOffsetForProbe();
                        const bool vis = g_host.toc->TipVisible();
                        if (prev >= 0 && off < prev) ++backwards;   // 只该在「回行首」时出现
                        if (prev >= 0 && off != prev) ++changes;
                        prev = off;
                        rf << "t=" << t << " off=" << off << " tip=" << (vis ? 1 : 0) << "\n";
                        wxTheApp->Yield(true);
                        wxMilliSleep(30);
                    }
                    rf << "changes=" << changes << " backwards=" << backwards
                       << " tip_shows=" << (g_host.toc->TipShowCount() - shows0)
                       << " tip_hides=" << (g_host.toc->TipHideCount() - hides0)
                       << " marquee_span=" << g_host.toc->MarqueeSpanOf(row) << "\n";
                    g_host.toc->StartMarqueeForProbe(-1);
                }
            }
            // 悬停呈现取证：模式 + 行可用宽/标题实测宽（判断是否需要滚动或折行）。
            if (std::filesystem::exists(dir + "sr_test_toc_preview.txt")) {
                bool expand = false;
                {
                    std::ifstream f(dir + "sr_test_toc_preview.txt");
                    std::string line;
                    while (std::getline(f, line))
                        if (line.rfind("expand=1", 0) == 0) expand = true;
                }
                std::filesystem::remove(dir + "sr_test_toc_preview.txt", hookEc);
                if (expand && g_host.toc) {   // 展开到全深度，深层行才量得到
                    g_host.toc->ExpandAll();
                    for (int k = 0; k < 10; ++k) { wxTheApp->Yield(true); wxMilliSleep(20); }
                }
                std::ofstream rf(dir + "sr_test_toc_preview_result.txt", std::ios::trunc);
                if (rf && g_host.toc) {
                    rf << "mode=" << (g_host.toc->Mode() == TocListView::HoverMode::Marquee ? "marquee"
                                      : g_host.toc->Mode() == TocListView::HoverMode::Grow  ? "grow"
                                                                                           : "legacy")
                       << " marquee_span=" << g_host.toc->MarqueeSpanOf(g_host.toc->HoverRowForProbeRow())
                       << " tip_visible=" << (g_host.toc->TipVisible() ? 1 : 0)
                       << " tip_shows=" << g_host.toc->TipShowCount()
                       << " tip_hides=" << g_host.toc->TipHideCount() << "\n";
                    rf << g_host.toc->ProbeRowWidths();
                }
            }
            if (std::filesystem::exists(dir + "sr_test_toc_probe.txt")) {
                std::string name;
                { std::ifstream f(dir + "sr_test_toc_probe.txt"); std::getline(f, name); }
                std::filesystem::remove(dir + "sr_test_toc_probe.txt", hookEc);
                while (!name.empty() && (name.back() == '\r' || name.back() == ' ')) name.pop_back();
                std::ofstream rf(dir + "sr_test_toc_probe_result.txt", std::ios::trunc);
                if (rf) {
                    rf << "toc=" << (g_host.toc ? 1 : 0) << "\n";
                    if (g_host.toc) {
                        // 逐行取证：覆盖「文字驱动」（长标题越栏）与「行宽驱动」（短标题）两条分支，
                        // 每行一张图（名加 -r<行号>）+ 一行判据。
                        std::string d = dir;
                        while (!d.empty() && (d.back() == '/' || d.back() == '\\')) d.pop_back();
                        std::string base = name;
                        if (base.size() > 4 && base.compare(base.size() - 4, 4, ".png") == 0)
                            base.resize(base.size() - 4);
                        const std::vector<int> rows = g_host.toc->TruncatedRows(4);
                        rf << "rows=" << rows.size() << "\n";
                        for (size_t i = 0; i < rows.size(); ++i) {
                            g_host.toc->SelectRow(rows[i]);
                            for (int k = 0; k < 12; ++k) { wxTheApp->Yield(true); wxMilliSleep(20); }
                            const std::string out = fs_parent_u8(d) + "/shots/" + base + "-r" +
                                                    std::to_string(rows[i]) + ".png";
                            std::string diag;
                            const bool okProbe = g_host.toc->SaveHoverProbe(out, &diag);
                            rf << "row=" << rows[i] << " probe=" << (okProbe ? 1 : 0) << " " << diag
                               << " tip=" << (g_host.toc->TipVisible() ? 1 : 0) << "\n";
                        }
                    }
                    rf << "done=1\n";
                    rf.flush();
                }
            }
        }
        if (std::filesystem::exists(dir + "sr_test_toc_png.txt")) {
            std::string name;
            std::vector<std::string> extra;
            {
                std::ifstream f(dir + "sr_test_toc_png.txt");
                std::getline(f, name);
                std::string line;
                while (std::getline(f, line)) {
                    while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
                        line.pop_back();
                    if (!line.empty()) extra.push_back(line);
                }
            }
            std::filesystem::remove(dir + "sr_test_toc_png.txt", hookEc);
            // 可选的态：`sel=<行>` 选中态、`hover=<行>` 悬停态（mock 要拍这两种态，
            // 而桌面抓图不可用、也没法真移鼠标）。都是走控件的真实状态字段。
            for (const std::string& e : extra) {
                if (e.rfind("sel=", 0) == 0) g_host.toc->SelectRow(std::atoi(e.c_str() + 4));
                else if (e.rfind("hover=", 0) == 0)
                    g_host.toc->HoverRowForProbe(std::atoi(e.c_str() + 6));
                else if (e.rfind("marquee=", 0) == 0)   // 摆到滚动动画的某一帧（中段/结尾）
                    g_host.toc->SetMarqueeOffsetForProbe(std::atoi(e.c_str() + 8));
                else if (e.rfind("grow=", 0) == 0)      // grow 原型的最终态（跳过迟滞）
                    g_host.toc->StartGrowForProbe(std::atoi(e.c_str() + 5));
            }
            if (g_host.toc && normalize_shot_name(name)) {
                while (!name.empty() && (name.back() == '\r' || name.back() == '\n')) name.pop_back();
                std::string d = dir;
                while (!d.empty() && (d.back() == '/' || d.back() == '\\')) d.pop_back();
                const std::string out = fs_parent_u8(d) + "/shots/" + name;
                std::string shotErr;
                const bool dirReady = ensure_shot_dir(out, shotErr);
                const wxSize sz = g_host.toc->GetClientSize();
                // 本地诊断补丁（不入库）：一帧不够，自绘目录栏的 paint 可能排在布局之后，
                // 单次 Refresh+Update 会抓到未绘制状态（整幅全黑）。多轮再 Blit。
                for (int i = 0; i < 3; ++i) {
                    g_host.toc->Refresh(false);
                    g_host.toc->Update();
                    wxTheApp->Yield(true);
                    wxMilliSleep(30);
                }
                wxBitmap bmp(sz);
                wxMemoryDC mem;
                mem.SelectObject(bmp);
                // 自绘控件：把窗口内容 Blit 到离屏位图即可（与平台无关）。
                wxClientDC tdc(g_host.toc);
                const bool printed = mem.Blit(wxPoint(0, 0), sz, &tdc, wxPoint(0, 0));
                mem.SelectObject(wxNullBitmap);
                bool ok = dirReady &&
                          bmp.SaveFile(wxString::FromUTF8(out.c_str()), wxBITMAP_TYPE_PNG);
                if (ok && !shot_written(out, shotErr)) ok = false;
                std::ofstream rd(dir + "sr_test_toc_png_result.txt", std::ios::trunc);
                if (rd) {
                    rd << "ok=" << (ok ? 1 : 0) << " paint=" << (printed ? 1 : 0)
                       << " w=" << sz.x << " h=" << sz.y
                       << " items=" << g_host.toc->GetModel().nodes.size()
                       << " rows=" << g_host.toc->RowCount()
                       << " err=" << (ok ? std::string("-") : shotErr)
                       << " out=" << out;
                }
            }
        }
        // 通用子窗口采帧：sr_test_window_png.txt = 窗口键 / 输出名（各一行）。
        // 键：canvas（正文画布）/ toc（目录栏）/ vscroll（自绘纵向滚动条）。
        // 位图按**设备像素**分配（DIP × 界面倍率），Blit 源尺寸仍传 DIP；按 DIP 分配
        // 会让 125% 下只截到左上 1/1.25——这是 ⑫/⑬ 两笔取证通道错的同一族。
        // 存在意义：滚动条拇指、目录栏这类独立子窗口此前没有任何真实界面证据。
        if (std::filesystem::exists(dir + "sr_test_window_png.txt")) {
            std::string key, name;
            {
                std::ifstream f(dir + "sr_test_window_png.txt");
                std::getline(f, key);
                std::getline(f, name);
            }
            std::filesystem::remove(dir + "sr_test_window_png.txt", hookEc);
            for (std::string* s : { &key, &name })
                while (!s->empty() && (s->back() == '\r' || s->back() == '\n')) s->pop_back();
            wxWindow* win = nullptr;
            if (key == "canvas") win = g_host.canvas;
            else if (key == "toc") win = g_host.toc;
            else if (key == "vscroll") win = g_host.vscroll;
            else if (key == "goto") win = goto_window();
            std::string report = "ok=0 key=" + key;
            if (!win) {
                report += " reason=unknown_or_missing_window";
            } else if (!normalize_shot_name(name)) {
                report += " reason=bad_name";
            } else {
                std::string d = dir;
                while (!d.empty() && (d.back() == '/' || d.back() == '\\')) d.pop_back();
                const std::string out = fs_parent_u8(d) + "/shots/" + name;
                std::string shotErr;
                const bool dirReady = ensure_shot_dir(out, shotErr);
                // 一帧不够：自绘控件（目录栏、滚动条）的 paint 可能排在定时器/布局之后，
                // 只做一次 Refresh+Update 会抓到未绘制状态（整幅全黑）。与
                // capture_find_bar_png 同口径：多轮 Refresh/Update/Yield 再 Blit。
                for (int i = 0; i < 3; ++i) {
                    win->Refresh(false);
                    win->Update();
                    wxTheApp->Yield(true);
                    wxMilliSleep(30);
                }
                const wxSize sz = win->GetClientSize();
                const double scale = plat::ui_scale_factor();
                const int pw = std::max(1, static_cast<int>(std::ceil(sz.x * scale)));
                const int ph = std::max(1, static_cast<int>(std::ceil(sz.y * scale)));
                wxBitmap bmp(pw, ph);
                wxMemoryDC mem;
                mem.SelectObject(bmp);
                wxClientDC wdc(win);
                const bool printed = mem.Blit(wxPoint(0, 0), sz, &wdc, wxPoint(0, 0));
                mem.SelectObject(wxNullBitmap);
                bool ok = dirReady &&
                          bmp.SaveFile(wxString::FromUTF8(out.c_str()), wxBITMAP_TYPE_PNG);
                if (ok && !shot_written(out, shotErr)) ok = false;
                // 三件套：dip / bitmap(=dip×scale) / ink 实际墨迹包围盒，外加 blank 判据。
                // blank=1（整幅与左上角同色）= 自绘内容没落到这条 Blit 通道上，
                // 这种图**不能**当像素证据（SIMP-16 的「目录栏黑帧」就是被它误导）。
                int bx0 = pw, by0 = ph, bx1 = -1, by1 = -1;
                int different = 0;
                {
                    wxImage img = bmp.ConvertToImage();
                    if (img.IsOk()) {
                        const unsigned char* data = img.GetData();   // 恒 RGB 三通道（alpha 另存）
                        const int channels = 3;
                        for (int y = 0; y < ph; ++y) {
                            for (int x = 0; x < pw; ++x) {
                                const int o = (y * pw + x) * channels;
                                if (std::abs(data[o] - data[0]) > 2 ||
                                    std::abs(data[o + 1] - data[1]) > 2 ||
                                    std::abs(data[o + 2] - data[2]) > 2) {
                                    ++different;
                                }
                                if (data[o] < 250 || data[o + 1] < 250 || data[o + 2] < 250) {
                                    if (x < bx0) bx0 = x;
                                    if (y < by0) by0 = y;
                                    if (x > bx1) bx1 = x;
                                    if (y > by1) by1 = y;
                                }
                            }
                        }
                    }
                }
                report = "ok=" + std::to_string(ok ? 1 : 0) + " key=" + key +
                         " paint=" + std::to_string(printed ? 1 : 0) +
                         " blank=" + std::to_string(different == 0 ? 1 : 0) +
                         " dip=" + std::to_string(sz.x) + "x" + std::to_string(sz.y) +
                         " scale=" + std::to_string(scale) +
                         " bitmap=" + std::to_string(pw) + "x" + std::to_string(ph) +
                         " ink=[" + std::to_string(bx0) + "," + std::to_string(by0) + ".." +
                         std::to_string(bx1) + "," + std::to_string(by1) + "]" +
                         " err=" + (ok ? std::string("-") : shotErr) + " out=" + out;
            }
            std::ofstream rd(dir + "sr_test_window_png_result.txt", std::ios::trunc);
            if (rd) rd << report;
            std::fprintf(stderr, "[winpng] %s\n", report.c_str());
            std::fflush(stderr);
        }
    }
    {
        // L1-b 补丁冒烟钩子：走与 Esc 键相同的清除路径（清空选区 + 重绘）。
        if (std::filesystem::exists(dir + "sr_test_esc.txt")) {
            std::filesystem::remove(dir + "sr_test_esc.txt", hookEc);
            esc_clear_selection();
        }
    }
    {
        // A1-2 冒烟钩子：命令面板浮层（独立 SR_SETTINGS_DIR 隔离）。
        // 文件首行可选为过滤词：预填并刷新结果列表；采帧期间禁用失焦自动收起。
        if (std::filesystem::exists(dir + "sr_test_palette.txt")) {
            std::string query;
            { std::ifstream f(dir + "sr_test_palette.txt"); std::getline(f, query); }
            std::filesystem::remove(dir + "sr_test_palette.txt", hookEc);
            g_host.paletteKeepOpen = true;
            open_palette();
            if (!query.empty() && g_host.paletteText) {
                g_host.paletteText->SetValue(wxString::FromUTF8(query));
                refresh_palette_rows();
            }
        }
    }
    {
        // 可观测性批取证钩子：主动触发一次访问违例，走崩溃保全过滤器落 dmp + meta。
        // 仅测试钩子通道使用；release 下 volatile 阻止空指针写被优化消除。
        if (std::filesystem::exists(dir + "sr_test_crash.txt")) {
            std::filesystem::remove(dir + "sr_test_crash.txt", hookEc);
            // 留证：证明钩子被消费过（否则「没落 dmp」与「钩子没跑」不可区分）。
            {
                std::ofstream rf(dir + "sr_test_crash_armed.txt", std::ios::trunc);
                rf << "armed=1 tabs=" << g_host.tabStates.size()
                   << " active=" << (g_host.active ? 1 : 0)
                   << " book=" << (g_host.active && g_host.active->book ? 1 : 0) << std::endl;
            }
            obs::crumb("test", "forced crash via sr_test_crash.txt");
            volatile int* bad = nullptr;
            *bad = 0x29;
        }
    }
    {
        // A-1：标签编排事件注入自测（真实主循环 + 异步开书链路，不依赖输入注入）。
        // 输入 sr_test_tabs_selftest.txt：第 1 行书 A、第 2 行书 B。
        // 输出 tabs_selftest_result.txt：逐项 PASS/FAIL，末行 PASS 或 FAIL n；
        // 跑完写 tab_snapshot.txt 并 ExitMainLoop，供 CTest 无人值守驱动。
        // 静态防重入：等待期间 Yield 会重入 hookTimer，必须以标志位挡住二次执行。
        static bool g_tabsSelfTestRan = false;
        if (!g_tabsSelfTestRan &&
            std::filesystem::exists(dir + "sr_test_tabs_selftest.txt")) {
            g_tabsSelfTestRan = true;
            std::string bookA, bookB, bookC;
            {
                std::ifstream f(dir + "sr_test_tabs_selftest.txt");
                std::getline(f, bookA);
                std::getline(f, bookB);
                std::getline(f, bookC);   // A-3：可选第三本（带脚本，验证引擎释放）
            }
            std::filesystem::remove(dir + "sr_test_tabs_selftest.txt", hookEc);
            auto trim_ws = [](std::string s) {
                while (!s.empty() && (s.back() == '\r' || s.back() == '\n' ||
                                      s.back() == ' ' || s.back() == '\t'))
                    s.pop_back();
                size_t b = 0;
                while (b < s.size() && (s[b] == ' ' || s[b] == '\t')) ++b;
                return s.substr(b);
            };
            bookA = trim_ws(bookA);
            bookB = trim_ws(bookB);
            bookC = trim_ws(bookC);
            // S-2：本自检覆盖多标签编排——显式打开多标签开关（产品默认关闭，
            // 否则开第二本书不再新增标签，后续断言全部落空）。
            const bool tabsWas = g_cfg.enable_tabs;
            g_cfg.enable_tabs = true;

            std::vector<std::string> results;
            auto check = [&results](bool ok, const std::string& what) {
                results.push_back(std::string(ok ? "PASS " : "FAIL ") + what);
            };
            auto wait_for = [](const std::function<bool()>& pred, int iters) {
                for (int i = 0; i < iters; ++i) {
                    if (pred()) return true;
                    if (wxTheApp) wxTheApp->Yield(true);
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                return pred();
            };
            auto tab_ready = [](size_t i) {
                return i < g_host.tabStates.size() && g_host.tabStates[i]->loaded &&
                       g_host.tabStates[i]->doc && g_host.tabStates[i]->book;
            };
            auto settle = [](int iters) {
                for (int i = 0; i < iters; ++i) {
                    if (wxTheApp) wxTheApp->Yield(true);
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
            };

            check(!bookA.empty() && !bookB.empty(), "input_paths");
            check(wait_for([] { return g_host.canvas != nullptr; }, 200), "canvas_ready");

            litehtml::document* docA = nullptr;
            const Book* bookPtrA = nullptr;
            litehtml::document* docB = nullptr;
            const Book* bookPtrB = nullptr;
            bool aReady = false;
            bool bReady = false;
            if (!bookA.empty() && !bookB.empty()) {
                // 1) 开书 A：唯一标签且加载完成（异步解析 → CallAfter 应用）。
                open_book(bookA);
                aReady = wait_for([&] {
                    return g_host.tabStates.size() == 1 && tab_ready(0);
                }, 2000);
                check(aReady, "open_A_loaded");
                if (aReady) docA = g_host.tabStates[0]->doc.get();
                // 2) 开书 B：第二个标签，A 文档原地保活。
                if (aReady) {
                    open_book(bookB);
                    bReady = wait_for([&] {
                        return g_host.tabStates.size() == 2 && tab_ready(1);
                    }, 2000);
                    check(bReady, "open_B_second_tab_loaded");
                    if (bReady)
                        check(g_host.tabStates[0]->doc.get() == docA,
                              "A_doc_survives_open_B");
                }
                // 预热：新书首章由 worker 采纳（prelayout_adopt_current 按设计清空
                // 同步排版缓存），先来回各切一次，让两本书都落到同步排版并建立缓存；
                // 后续断言针对稳态切换（用户反复切换的真实路径）零重建。
                if (bReady) {
                    host::tabs_switch(0);
                    settle(20);
                    host::tabs_switch(1);
                    settle(20);
                    docA = g_host.tabStates[0]->doc.get();
                    bookPtrA = g_host.tabStates[0]->book.get();
                    docB = g_host.tabStates[1]->doc.get();
                    bookPtrB = g_host.tabStates[1]->book.get();
                    check(docA && docB, "warmup_docs_alive");
                }
                // 3) 切回 A：零重建快路径（active 重指且 doc/Book 指针不变）。
                if (bReady) {
                    const bool sw = host::tabs_switch(0);
                    check(sw && tab_index_of(g_host.active) == 0, "switch_to_A_active");
                    check(g_host.active->doc.get() == docA, "switch_to_A_zero_rebuild_doc");
                    check(g_host.active->book.get() == bookPtrA,
                          "switch_to_A_zero_rebuild_book");
                }
                // 4) 身份去重：同一本书再次登记命中既有标签，不新增标签。
                if (aReady) {
                    const int dup = host::tabs_add_instance(bookA);
                    check(dup == 0 && g_host.tabStates.size() == 2,
                          "identity_dedupe_same_path");
#ifdef _WIN32
                    std::string variant = bookA;
                    for (char& c : variant)
                        if (c == '/') c = '\\';
                    const int dup2 = host::tabs_add_instance(variant);
                    check(dup2 == 0 && g_host.tabStates.size() == 2,
                          "identity_dedupe_backslash_variant");
#endif
                }
                // 5) 切到 B：B 文档/书指针不变。
                if (bReady) {
                    const bool sw = host::tabs_switch(1);
                    check(sw && tab_index_of(g_host.active) == 1, "switch_to_B_active");
                    check(g_host.active->doc.get() == docB, "switch_to_B_doc_preserved");
                    check(g_host.active->book.get() == bookPtrB,
                          "switch_to_B_book_preserved");
                }
                // 6) 关闭 B：回落 A，A 文档/书指针不变（零重建）。
                if (bReady) {
                    // A-3：关闭前用弱引用观察 B 的文档，关闭后应无残留持有者。
                    std::weak_ptr<litehtml::document> weakDocB = g_host.tabStates[1]->doc;
                    host::tabs_close(1);
                    check(g_host.tabStates.size() == 1, "close_B_tab_count");
                    wait_for([] { return tab_index_of(g_host.active) == 0; }, 200);
                    check(tab_index_of(g_host.active) == 0, "close_B_fallback_active_A");
                    check(weakDocB.expired(), "close_B_doc_released");
                    check(g_host.active->doc.get() == docA, "close_B_A_doc_preserved");
                    check(g_host.tabStates[0]->book.get() == bookPtrA,
                          "close_B_A_book_preserved");
                }
                // 7) A-3：切换失败不改变 active / 选中（失败回滚不变量）。
                if (aReady) {
                    const int selBefore = g_host.tabs ? g_host.tabs->GetSelection() : -1;
                    TabState* activeBefore = g_host.active;
                    const bool bad = host::tabs_switch(
                        static_cast<int>(g_host.tabStates.size()) + 5);
                    check(!bad, "switch_invalid_returns_false");
                    check(g_host.active == activeBefore, "switch_invalid_active_unchanged");
                    if (g_host.tabs)
                        check(g_host.tabs->GetSelection() == selBefore,
                              "switch_invalid_selection_unchanged");
                }
                // 8) A-3：含脚本样本书打开/关闭——文档随标签关闭释放（无残留）。
                if (aReady && !bookC.empty()) {
                    open_book(bookC);
                    const bool cReady = wait_for([&] {
                        return g_host.tabStates.size() == 2 && tab_ready(1);
                    }, 2000);
                    check(cReady, "open_C_loaded");
                    if (cReady) {
                        std::weak_ptr<litehtml::document> weakDocC =
                            g_host.tabStates[1]->doc;
                        host::tabs_close(1);
                        wait_for([&] { return tab_index_of(g_host.active) == 0; }, 200);
                        check(weakDocC.expired(), "close_C_doc_released");
                    }
                }
            }

            // 9) S-2：关闭多标签开关——标签集合收敛为单个（单阅读视图）、标签栏隐藏。
            // 本步刻意不额外开书：开书代际断言要求切标签/关标签不得触发重新开书。
            {
                tabs_set_mode_impl(false);
                check(!g_cfg.enable_tabs, "single_mode_flag_off");
                check(static_cast<int>(g_host.tabStates.size()) <= 1,
                      "single_mode_collapsed_to_one_tab");
                check(g_host.tabs == nullptr || !g_host.tabs->IsShown(),
                      "single_mode_tabbar_hidden");
            }
            g_cfg.enable_tabs = tabsWas;
            int fails = 0;
            for (const auto& r : results)
                if (r.rfind("FAIL ", 0) == 0) ++fails;
            {
                std::ofstream rf(dir + "tabs_selftest_result.txt", std::ios::trunc);
                if (rf) {
                    for (const auto& r : results) rf << r << '\n';
                    rf << (results.empty() ? std::string("FAIL empty:no_checks")
                                           : (fails == 0 ? std::string("PASS")
                                                         : "FAIL " + std::to_string(fails)))
                       << '\n';
                }
            }
            write_test_snapshot();
            if (wxTheApp) wxTheApp->ExitMainLoop();
        }
    }
}

} // namespace ui_portable

#else

namespace ui_portable {
void poll_test_hooks() {}
} // namespace ui_portable

#endif // SR_ENABLE_TEST_HOOKS
