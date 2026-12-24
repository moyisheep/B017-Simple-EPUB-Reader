// SIMP-34 重构：TestHooks.cpp 的 poll_test_hooks_body() 按区段拆分（纯机械搬移）。
// 本文件承载原 body 的第 3/4 段，块顺序与原文一致；没有任何逻辑改动。
#include "TestHooksSupport.h"
#include "../Book/DjvuCodec.h"   // S2：JB2/MMR 掩码解码次数（缓存命中判据）

#if defined(SR_ENABLE_TEST_HOOKS) && SR_ENABLE_TEST_HOOKS

namespace ui_portable {

void poll_hooks_part3(const std::string& dir)
{
    std::error_code hookEc;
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
        // SIMP-34 滚动 v2 判据钩子：真实连续输入串（定时器驱动，不阻塞 UI）。
        // 内容 "<count> <intervalMs> <dy>"：每 intervalMs 投一次 wheel_step(dy)，
        // 投满后停表并写 sr_test_wheel_burst_done.txt（sent/ms）。
        // 为什么要这个：文件钩子逐格「写→等 done」的往返是秒级，投不出「连续滚 3 秒」。
        if (std::filesystem::exists(dir + "sr_test_wheel_burst.txt")) {
            int count = 40, interval = 25, dy = 80;
            {
                std::ifstream f(dir + "sr_test_wheel_burst.txt");
                if (f) f >> count >> interval >> dy;
            }
            std::filesystem::remove(dir + "sr_test_wheel_burst.txt", hookEc);
            std::filesystem::remove(dir + "sr_test_wheel_burst_done.txt", hookEc);
            static wxTimer* burstTimer = nullptr;
            static int burstLeft = 0, burstDy = 0, burstSent = 0;
            static std::string burstDir;
            static std::chrono::steady_clock::time_point burstT0{};
            if (!burstTimer && g_host.canvas) {
                burstTimer = new wxTimer(g_host.canvas, wxID_HIGHEST + 97);
                g_host.canvas->Bind(wxEVT_TIMER, [](wxTimerEvent& e) {
                    if (e.GetId() != wxID_HIGHEST + 97) return;
                    if (burstLeft > 0) {
                        wheel_step(burstDy);
                        --burstLeft;
                        ++burstSent;
                    }
                    if (burstLeft <= 0 && burstTimer) {
                        burstTimer->Stop();
                        const double ms = std::chrono::duration<double, std::milli>(
                                              std::chrono::steady_clock::now() - burstT0)
                                              .count();
                        std::ofstream rf(burstDir + "sr_test_wheel_burst_done.txt",
                                         std::ios::trunc);
                        if (rf) rf << "sent=" << burstSent << " ms=" << ms << std::endl;
                    }
                }, wxID_HIGHEST + 97);
            }
            if (burstTimer && g_host.canvas) {
                burstLeft = count;
                burstSent = 0;
                burstDy = dy;
                burstDir = dir;
                burstT0 = std::chrono::steady_clock::now();
                burstTimer->Start(std::max(1, interval));
            }
        }
        // SIMP-34 键位表取证钩子：sr_test_keymap.txt 每行一个手势
        // （[ctrl+][shift+][alt+] + esc/tab/f11/pgdn/pgup/space/up/down/left/right/
        //   home/end/m/j/c/n/f3，或单个字母），逐个投进画布**真实**的 KEY_DOWN 处理器。
        // 每步写一行：命中的绑定 id + 动作 id + 前后状态（位置/选区/目录/全屏），
        // 用来断言「每个键真的落到预期动作并产生了相应后果」，而不是「表里写了」。
        if (std::filesystem::exists(dir + "sr_test_keymap.txt")) {
            std::vector<std::string> specs;
            {
                std::ifstream f(dir + "sr_test_keymap.txt");
                std::string line;
                while (std::getline(f, line)) {
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    if (!line.empty()) specs.push_back(line);
                }
            }
            std::filesystem::remove(dir + "sr_test_keymap.txt", hookEc);
            std::ofstream rf(dir + "sr_test_keymap_done.txt", std::ios::trunc);
            if (rf && g_host.active && g_host.canvas) {
                auto snap = []() {
                    return std::array<double, 8>{
                        g_host.active ? static_cast<double>(g_host.active->scroll_y) : -1.0,
                        g_host.active
                            ? (g_host.active->selection.empty() ? 0.0 : 1.0)
                            : -1.0,
                        g_host.active
                            ? static_cast<double>(g_host.active->textSel.end >
                                                          g_host.active->textSel.begin
                                                      ? g_host.active->textSel.end -
                                                            g_host.active->textSel.begin
                                                      : 0)
                            : -1.0,
                        (g_host.toc && g_host.toc->IsShown()) ? 1.0 : 0.0,
                        (g_host.findBar && g_host.findBar->IsShown()) ? 1.0 : 0.0,
                        (g_host.palettePanel && g_host.palettePanel->IsShown()) ? 1.0 : 0.0,
                    };
                };
                auto fullscreen_now = []() -> int {
                    if (!g_host.canvas) return -1;
                    wxWindow* top = wxGetTopLevelParent(g_host.canvas);
                    wxFrame* frame = wxDynamicCast(top, wxFrame);
                    return (frame && frame->IsFullScreen()) ? 1 : 0;
                };
                auto* handler = g_host.canvas->GetEventHandler();
                rf << "hook=1 steps=" << specs.size() << "\n";
                int step = 0;
                for (const std::string& spec : specs) {
                    bool ctrl = false, shift = false, alt = false;
                    std::string name = spec;
                    for (;;) {
                        if (name.rfind("ctrl+", 0) == 0) { ctrl = true; name = name.substr(5); }
                        else if (name.rfind("shift+", 0) == 0) { shift = true; name = name.substr(6); }
                        else if (name.rfind("alt+", 0) == 0) { alt = true; name = name.substr(4); }
                        else break;
                    }
                    int code = 0;
                    if (name == "esc") code = WXK_ESCAPE;
                    else if (name == "tab") code = WXK_TAB;
                    else if (name == "f11") code = WXK_F11;
                    else if (name == "f3") code = WXK_F3;
                    else if (name == "pgdn") code = WXK_PAGEDOWN;
                    else if (name == "pgup") code = WXK_PAGEUP;
                    else if (name == "space") code = WXK_SPACE;
                    else if (name == "up") code = WXK_UP;
                    else if (name == "down") code = WXK_DOWN;
                    else if (name == "left") code = WXK_LEFT;
                    else if (name == "right") code = WXK_RIGHT;
                    else if (name == "home") code = WXK_HOME;
                    else if (name == "end") code = WXK_END;
                    else if (name.size() == 1) {
                        code = std::toupper(static_cast<unsigned char>(name[0]));
                    }
                    if (code == 0) {
                        rf << "step=" << step << " spec=" << spec << " error=key_not_recognized\n";
                        rf.flush();
                        ++step;
                        continue;
                    }
                    cmds::KeyGesture g;
                    g.key = keymap_neutral_key(code);
                    g.ctrl = ctrl;
                    g.shift = shift;
                    g.alt = alt;
                    const keymap::Binding* b = keymap::resolve(keymap::Scope::Reading, g);
                    const std::array<double, 8> before = snap();
                    const double g_before = nav_global_now();
                    const int fs0 = fullscreen_now();
                    wxKeyEvent down(wxEVT_KEY_DOWN, code);
                    // 修饰键必须真的写进 m_flags：真实平台从 SDL mods 填这里，钩子
                    // 不填就等于「所有注入事件都没有 Ctrl/Shift/Alt」——2026-12-22
                    // 第一次跑就是这样把 Shift+Space 当成 Space、把 Ctrl+Home 当成 Home。
                    if (ctrl) down.m_flags |= wxMouseEvent::FL_CTRL;
                    if (shift) down.m_flags |= wxMouseEvent::FL_SHIFT;
                    if (alt) down.m_flags |= wxMouseEvent::FL_ALT;
                    down.SetEventObject(g_host.canvas);
                    handler->ProcessEvent(down);
                    if (wxTheApp) wxTheApp->Yield(true);
                    // 平滑滚动开着时，按键位移是**动画**：只 Yield 一次读到的是飞行中的
                    // 位置（2026-12-22 实测 Up 读到比按下点更高，是上一帧动画还在收尾）。
                    // 这里等它收敛（最多 400 ms）再取快照，判据才有确定性。
                    {
                        double prevPos = nav_global_now();
                        for (int w = 0; w < 16; ++w) {
                            if (wxTheApp) wxTheApp->Yield(true);
                            std::this_thread::sleep_for(std::chrono::milliseconds(25));
                            const double pos = nav_global_now();
                            if (std::fabs(pos - prevPos) < 0.01) break;
                            prevPos = pos;
                        }
                    }
                    const std::array<double, 8> after = snap();
                    const double g_after = nav_global_now();
                    const int fs1 = fullscreen_now();
                    rf << "step=" << step << " spec=" << spec
                       << " g0=" << g_before << " g1=" << g_after
                       << " bound=" << (b ? b->id : "-")
                       << " action=" << (b ? keymap::action_id(b->action) : "none")
                       << " scroll0=" << before[0] << " scroll1=" << after[0]
                       << " sel0=" << before[1] << " sel1=" << after[1]
                       << " tsel0=" << before[2] << " tsel1=" << after[2]
                       << " toc0=" << before[3] << " toc1=" << after[3]
                       << " fbar0=" << before[4] << " fbar1=" << after[4]
                       << " pal0=" << before[5] << " pal1=" << after[5]
                       << " fs0=" << fs0 << " fs1=" << fs1 << "\n";
                    rf.flush();
                    ++step;
                }
                rf << "app_alive=1\n";
            }
        }
        // 阅读体验清单第 10 条：长按连翻 / 滚轮加速度取证钩子。
        //   sr_test_keyhold.txt  : 首行键名（pgdn/pgup/up/down/left/right/space）、次行按住毫秒
        //   sr_test_wheel_seq.txt: 首行事件数、次行间隔毫秒、三行 dy（物理 px）
        // 两者都走产品真实入口（wxEVT_KEY_DOWN → nav_key_action+重复节拍 / wheel_step）。
        if (std::filesystem::exists(dir + "sr_test_keyhold.txt")) {
            std::string name;
            int holdMs = 1000;
            {
                std::ifstream f(dir + "sr_test_keyhold.txt");
                if (f) { std::getline(f, name); if (!(f >> holdMs)) holdMs = 1000; }
            }
            std::filesystem::remove(dir + "sr_test_keyhold.txt", hookEc);
            int code = 0;
            if (name == "pgdn") code = WXK_PAGEDOWN;
            else if (name == "pgup") code = WXK_PAGEUP;
            else if (name == "up") code = WXK_UP;
            else if (name == "down") code = WXK_DOWN;
            else if (name == "left") code = WXK_LEFT;
            else if (name == "right") code = WXK_RIGHT;
            else if (name == "space") code = WXK_SPACE;
            std::ofstream rf(dir + "sr_test_keyhold_done.txt", std::ios::trunc);
            if (rf && code != 0 && g_host.canvas) {
                extern long long key_repeat_count_for_test();
                extern void key_repeat_reset_for_test();
                key_repeat_reset_for_test();
                auto* handler = g_host.canvas->GetEventHandler();
                const double g0 = nav_global_now();
                wxKeyEvent down(wxEVT_KEY_DOWN, code);
                down.SetEventObject(g_host.canvas);
                handler->ProcessEvent(down);
                const auto t0 = std::chrono::steady_clock::now();
                while (g_host.canvas && wxTheApp &&
                       std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - t0).count() < holdMs) {
                    wxTheApp->Yield(true);
                    std::this_thread::sleep_for(std::chrono::milliseconds(4));
                }
                const long long repeats = key_repeat_count_for_test();
                wxKeyEvent up(wxEVT_KEY_UP, code);
                up.SetEventObject(g_host.canvas);
                handler->ProcessEvent(up);
                // 先松开再取基准：否则「采样 → 派发松开」之间还会有一个节拍落地，
                // 被误记成「松开后还在翻」（2026-12-22 首次跑就是这么红的）。
                const double gRelease = nav_global_now();
                // 松开后再等 400 ms：必须一页都不多翻。
                const auto t1 = std::chrono::steady_clock::now();
                while (g_host.canvas && wxTheApp &&
                       std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - t1).count() < 400) {
                    wxTheApp->Yield(true);
                    std::this_thread::sleep_for(std::chrono::milliseconds(4));
                }
                const double gAfter = nav_global_now();
                // 再等 400 ms 取第二点：位置在「松开后立刻」可能还有一次已经排队的
                // 章节余量补上（跨章边界时 contPendingScroll 异步续），那不是按键还在翻页。
                // 判据用 tail（第二次间隔内的变化）+ repeats_after（重复计数不再增长）。
                const auto t2 = std::chrono::steady_clock::now();
                while (g_host.canvas && wxTheApp &&
                       std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now() - t2).count() < 400) {
                    wxTheApp->Yield(true);
                    std::this_thread::sleep_for(std::chrono::milliseconds(4));
                }
                const double gTail = nav_global_now();
                const long long repeatsAfter = key_repeat_count_for_test();
                rf << "key=" << name << " hold_ms=" << holdMs
                   << " repeats=" << repeats
                   << " repeats_after=" << repeatsAfter
                   << " g0=" << g0 << " g_release=" << gRelease << " g_after=" << gAfter
                   << " g_tail=" << gTail
                   << " released_growth=" << (std::fabs(gAfter - gRelease) > 0.5 ? 1 : 0)
                   << " tail_growth=" << (std::fabs(gTail - gAfter) > 0.5 ? 1 : 0)
                   << "\n";
            } else if (rf) {
                rf << "error=key_not_recognized_or_no_canvas name=" << name << "\n";
            }
        }
        // 平滑滚动「不平滑」专项（用户原话：开了还没不开的体验好）：
        //   sr_test_anim_trace.txt : 首行 dy（物理 px，正=向下）、次行采样毫秒数
        // 注入**一次**滚轮（与真机同一出口 wheel_step）后每 ~2 ms 采样位置，落
        //   sr_test_anim_trace_done.txt
        //     first_ms  输入 → 首次位移（本次事件真正开始动的时间）
        //     steps     位置变化次数（= 这段动画实际出的帧数）
        //     gap_*     相邻两次位置变化的间隔 p50/p99/max
        //     settle_ms 注入 → 位置不再变化
        //     residual  收敛后 200 ms 内位置是否仍在动（残余动画，应为 0）
        //     delta     本次总位移（开/不开两条腿必须一致）
        //     anim_active 采样结束时动画标志（诚实记录，不靠推断）
        if (std::filesystem::exists(dir + "sr_test_anim_trace.txt")) {
            int dy = 120, sampleMs = 800;
            {
                std::ifstream f(dir + "sr_test_anim_trace.txt");
                if (f) { f >> dy; if (!(f >> sampleMs)) sampleMs = 800; }
            }
            std::filesystem::remove(dir + "sr_test_anim_trace.txt", hookEc);
            std::ofstream rf(dir + "sr_test_anim_trace_done.txt", std::ios::trunc);
            if (rf && g_host.active) {
                extern double smooth_target_g_for_test();
                extern bool smooth_anim_active_for_test();
                using Clock = std::chrono::steady_clock;
                const auto t0 = Clock::now();
                // 位移基准必须在**投事件之前**取：之前是在收敛后才算 delta，等于
                // 「位移 = 当前位置 - 当前位置」恒 0（2026-12-22 第一次跑就是这么假绿的）。
                const double gBefore = nav_global_now();
                wheel_step(dy);
                double firstMs = -1.0;
                double last = 0.0;
                double lastChangeMs = 0.0;
                int steps = 0;
                std::vector<double> gaps;
                for (;;) {
                    if (wxTheApp) wxTheApp->Yield(true);
                    const double ms =
                        std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
                    if (ms >= sampleMs) break;
                    const double pos = nav_global_now();
                    if (steps == 0 || std::fabs(pos - last) > 0.01) {
                        if (firstMs < 0.0) firstMs = ms;
                        if (steps > 0) gaps.push_back(ms - lastChangeMs);
                        last = pos;
                        lastChangeMs = ms;
                        ++steps;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                const double settleMs = lastChangeMs;
                const double settledPos = last;
                // 残余动画：收敛后再等 200 ms，位置只要还在动就是「停下来还在漂」。
                const auto t1 = Clock::now();
                while (std::chrono::duration<double, std::milli>(Clock::now() - t1).count() < 200.0) {
                    if (wxTheApp) wxTheApp->Yield(true);
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                }
                const double residual = std::fabs(nav_global_now() - settledPos);
                std::sort(gaps.begin(), gaps.end());
                auto pct = [&gaps](double p) -> double {
                    if (gaps.empty()) return -1.0;
                    const std::size_t i = static_cast<std::size_t>(p * (gaps.size() - 1));
                    return gaps[i];
                };
                rf << "anim=" << (g_cfg.enableScrollAnimation ? 1 : 0)
                   << " dy=" << dy << " first_ms=" << firstMs << " steps=" << steps
                   << " gap_p50=" << pct(0.5) << " gap_p99=" << pct(0.99)
                   << " gap_max=" << (gaps.empty() ? -1.0 : gaps.back())
                   << " settle_ms=" << settleMs << " residual=" << residual
                   << " delta=" << (settledPos - gBefore) << " pos=" << settledPos
                   << " anim_active=" << (smooth_anim_active_for_test() ? 1 : 0)
                   << " vh=" << viewport_h_doc() << "\n";
            }
        }
        if (std::filesystem::exists(dir + "sr_test_wheel_seq.txt")) {
            int count = 10, gapMs = 16, dy = 120;
            {
                std::ifstream f(dir + "sr_test_wheel_seq.txt");
                if (f) { f >> count; if (!(f >> gapMs)) gapMs = 16; if (!(f >> dy)) dy = 120; }
            }
            std::filesystem::remove(dir + "sr_test_wheel_seq.txt", hookEc);
            std::ofstream rf(dir + "sr_test_wheel_seq_done.txt", std::ios::trunc);
            if (rf && g_host.active) {
                extern double smooth_target_g_for_test();
                double prev = smooth_target_g_for_test();
                double sum = 0.0, maxOne = 0.0;
                // 只 sleep 不 pump：真机滚轮到达间隔内主循环不会替每个事件做一次全帧
                // 重绘；这里若每事件 Yield，Yield 的耗时会把「间隔」撑到 >150 ms，
                // 加速度窗口永远命中不了（2026-12-22 实测）。
                for (int i = 0; i < count; ++i) {
                    wheel_step(dy);
                    const double now = smooth_target_g_for_test();
                    const double d = now - prev;
                    sum += d;
                    if (std::fabs(d) > std::fabs(maxOne)) maxOne = d;
                    prev = now;
                    std::this_thread::sleep_for(std::chrono::milliseconds(gapMs));
                }
                rf << "events=" << count << " gap_ms=" << gapMs << " dy=" << dy
                   << " total=" << sum << " max_one=" << maxOne
                   << " vh=" << viewport_h_doc()
                   << "\n";
            }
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
        // 目录点击当前项逐帧追踪：从别的章点子项，按帧采样 SelectedNode，确认不先闪父项。
        if (std::filesystem::exists(dir + "sr_test_toc_clicktrace.txt")) {
            std::string needle;
            { std::ifstream f(dir + "sr_test_toc_clicktrace.txt"); std::getline(f, needle); }
            while (!needle.empty() && (needle.back() == '\r' || needle.back() == '\n'))
                needle.pop_back();
            std::filesystem::remove(dir + "sr_test_toc_clicktrace.txt", hookEc);
            std::ofstream rf(dir + "sr_test_toc_clicktrace_result.txt", std::ios::trunc);
            int found = -1;
            if (g_host.toc && !needle.empty()) {
                const toc_model::Model& m = g_host.toc->GetModel();
                for (size_t i = 0; i < m.nodes.size(); ++i) {
                    if (m.nodes[i].note) continue;
                    if (m.nodes[i].label.find(needle) != std::string::npos) {
                        found = static_cast<int>(i);
                        break;
                    }
                }
            }
            rf << "target=" << found << " spine0=" << g_host.active->cur_spine;
            if (found >= 0 && g_host.toc) {
                const toc_model::Model& m0 = g_host.toc->GetModel();
                if (found < static_cast<int>(m0.nodes.size()))
                    rf << " href=[" << m0.nodes[static_cast<size_t>(found)].href << "] spineN="
                       << m0.nodes[static_cast<size_t>(found)].spine;
            }
            rf << "\n";
            if (found >= 0 && g_host.toc) {
                g_host.toc->SetSelectedNode(found, true);
                if (g_host.toc->OnActivate) g_host.toc->OnActivate(found);
                rf << "after_onactivate sel=" << g_host.toc->SelectedNode()
                   << " pending=[" << g_host.active->pendingFragment << "]"
                   << " spine=" << g_host.active->cur_spine
                   << " scroll=" << g_host.active->scroll_y << "\n";
                for (int i = 0; i < 120 && wxTheApp; ++i) {
                    wxTheApp->Yield(true);
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    rf << "t" << i << " sel=" << g_host.toc->SelectedNode()
                       << " spine=" << g_host.active->cur_spine
                       << " scroll=" << static_cast<int>(g_host.active->scroll_y)
                       << " doc_h=" << static_cast<int>(g_host.active->doc_h)
                       << " pending=" << (!g_host.active->pendingFragment.empty() ? 1 : 0) << "\n";
                }
                const toc_model::Model& m = g_host.toc->GetModel();
                for (int d = -2; d <= 2; ++d) {
                    const int ni = found + d;
                    if (ni < 0 || ni >= static_cast<int>(m.nodes.size())) continue;
                    const std::string& href = m.nodes[static_cast<size_t>(ni)].href;
                    const size_t hash = href.find('#');
                    float y = -1.0f;
                    bool hit = false;
                    if (hash != std::string::npos) hit = fragment_y(href.substr(hash + 1), y);
                    rf << "node" << ni << " href=[" << href << "] fy=" << (hit ? 1 : 0)
                       << " y=" << y << " label=[" << m.nodes[static_cast<size_t>(ni)].label << "]\n";
                }
            }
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
                  << " toast=[" << (toast_active() ? toast_text() : std::string()) << "]"
                  << " toast_rect=" << toast_band_x() << "," << toast_band_y() << ","
                  << toast_band_w() << "," << toast_band_h()
                  << " toast_px=" << (toast_band_w() * toast_band_h())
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
                  << " enc=[" << (g_host.active->book ? status_text_encoding(g_host.active->formatInfoCache.get(*g_host.active->book)) : std::string()) << "]"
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
                  << "] dataDirCfg=[" << g_cfg.data_dir << "]"
                  // S2 分层缓存判据：JB2/MMR 掩码解码次数（进程级单调计数）。
                  << " djc_jb2=" << djc::decode_counts().jb2
                  << " djc_mmr=" << djc::decode_counts().mmr;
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
}

} // namespace ui_portable

#endif // SR_ENABLE_TEST_HOOKS
