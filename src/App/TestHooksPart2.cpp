// SIMP-34 重构：TestHooks.cpp 的 poll_test_hooks_body() 按区段拆分（纯机械搬移）。
// 本文件承载原 body 的第 2/4 段，块顺序与原文一致；没有任何逻辑改动。
#include "TestHooksSupport.h"

#if defined(SR_ENABLE_TEST_HOOKS) && SR_ENABLE_TEST_HOOKS

namespace ui_portable {

void poll_hooks_part2(const std::string& dir)
{
    std::error_code hookEc;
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
        // 诊断钩子：按链接文字/ href 子串列出当前章内锚点，并报告 fragment 目标是否在树中。
        // 输入：needle（可为空=列出前 30 条）；输出 sr_test_anchors_dump.txt。
        if (std::filesystem::exists(dir + "sr_test_anchors.txt")) {
            std::string needle;
            { std::ifstream f(dir + "sr_test_anchors.txt"); std::getline(f, needle); }
            std::filesystem::remove(dir + "sr_test_anchors.txt", hookEc);
            std::ofstream rf(dir + "sr_test_anchors_dump.txt", std::ios::trunc);
            int listed = 0;
            if (g_host.active && g_host.active->doc) {
                std::function<void(const litehtml::element::ptr&)> walk =
                    [&](const litehtml::element::ptr& el) {
                        if (!el || listed >= 40) return;
                        const char* href = el->get_attr("href");
                        if (href && *href) {
                            std::string text;
                            try { text = el->get_inner_text(); } catch (...) {}
                            const std::string h(href);
                            if (needle.empty() || h.find(needle) != std::string::npos ||
                                text.find(needle) != std::string::npos) {
                                std::string frag;
                                const size_t hash = h.find('#');
                                if (hash != std::string::npos) frag = h.substr(hash + 1);
                                int id_hits = 0, aid_hits = 0;
                                std::string target_tag;
                                if (!frag.empty()) {
                                    std::function<void(const litehtml::element::ptr&)> find =
                                        [&](const litehtml::element::ptr& n) {
                                            if (!n) return;
                                            const char* id = n->get_attr("id");
                                            const char* nm = n->get_attr("name");
                                            if (id && frag == id) { ++id_hits; if (target_tag.empty()) target_tag = n->get_tagName(); }
                                            if (nm && frag == nm) { ++id_hits; if (target_tag.empty()) target_tag = n->get_tagName(); }
                                            if (id && std::string(id).find(frag) != std::string::npos) ++aid_hits;
                                            for (const auto& c : n->children()) find(c);
                                        };
                                    find(g_host.active->doc->root());
                                }
                                rf << "href=[" << h << "] text=[" << text.substr(0, 60) << "] frag=["
                                   << frag << "] id_hits=" << id_hits << " id_contains=" << aid_hits
                                   << " tag=[" << target_tag << "]\n";
                                ++listed;
                            }
                        }
                        for (const auto& c : el->children()) walk(c);
                    };
                walk(g_host.active->doc->root());
            }
            rf << "listed=" << listed << "\n";
            rf.flush();
            // 原始章节 HTML 片段（定位 id 缺失是转换层丢的还是 DOM 层丢的）。
            if (g_host.active && g_host.active->book && g_host.active->cur_spine >= 0) {
                const auto& sp = g_host.active->book->get_spine();
                if (g_host.active->cur_spine < static_cast<int>(sp.size())) {
                    const std::string raw =
                        g_host.active->book->get_content(sp[static_cast<size_t>(g_host.active->cur_spine)].href).html;
                    std::ofstream rawf(dir + "sr_test_anchors_raw.txt", std::ios::trunc);
                    if (rawf) {
                        auto dumpAround = [&](const std::string& key) {
                            size_t p = raw.find(key);
                            int occ = 0;
                            while (p != std::string::npos && occ < 6) {
                                ++occ;
                                rawf << "key=[" << key << "] at=" << static_cast<long long>(p) << "\n";
                                const size_t a = p > 200 ? p - 200 : 0;
                                rawf << raw.substr(a, 500) << "\n----\n";
                                p = raw.find(key, p + key.size());
                            }
                            if (occ == 0) rawf << "key=[" << key << "] absent\n";
                        };
                        dumpAround("Fig. 5.13");
                        if (!needle.empty()) dumpAround(needle);
                        if (!needle.empty()) {
                            // 搜索 needle 之后出现的所有 id/aid 片段里的随机 id 候选。
                            const size_t hash = needle.find('#');
                            if (hash != std::string::npos) dumpAround(needle.substr(hash + 1));
                        }
                        rawf.flush();
                    }
                }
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
}

// SIMP-37 验收通道（平台级）：真实鼠标链路上「按下状态」是否同步，只能经平台派发才验得到。
// 应用层自建 wx 事件再手写 m_leftDown = true 会绕过 set_flags，等于用恒真量当判据。
//   sr_test_pdrag.txt   = x1 y1 x2 y2 [steps]  → 拖选后落 sr_test_pdrag_dump.txt
//   sr_test_pdclick.txt = x y                  → 平台级双击后落 sr_test_pdclick_dump.txt
namespace {

void sel_state_dump(const std::string& path, const char* tag)
{
    std::ofstream rf(path, std::ios::trunc);
    if (!rf || !g_host.active) return;
    const std::string text = extract_selection_text();
    rf << tag << " sel_begin=" << g_host.active->textSel.begin
       << " sel_end=" << g_host.active->textSel.end
       << " sel_valid=" << (g_host.active->textSel.valid ? 1 : 0)
       << " textlen=" << text.size() << std::endl;
}

} // namespace

void poll_platform_sel_probes(const std::string& dir)
{
    std::error_code hookEc;
    if (std::filesystem::exists(dir + "sr_test_pdrag.txt")) {
        int x1 = 0, y1 = 0, x2 = 0, y2 = 0, steps = 14;
        {
            std::ifstream f(dir + "sr_test_pdrag.txt");
            if (f) f >> x1 >> y1 >> x2 >> y2 >> steps;
        }
        std::filesystem::remove(dir + "sr_test_pdrag.txt", hookEc);
        if (g_host.canvas) plat::probe_drag_at(g_host.canvas, x1, y1, x2, y2, steps);
        if (wxTheApp) wxTheApp->Yield(true);
        sel_state_dump(dir + "sr_test_pdrag_dump.txt", "pdrag");
    }
    if (std::filesystem::exists(dir + "sr_test_pdclick.txt")) {
        int x = 0, y = 0;
        {
            std::ifstream f(dir + "sr_test_pdclick.txt");
            if (f) f >> x >> y;
        }
        std::filesystem::remove(dir + "sr_test_pdclick.txt", hookEc);
        if (g_host.canvas) plat::probe_dclick_at(g_host.canvas, x, y);
        if (wxTheApp) wxTheApp->Yield(true);
        sel_state_dump(dir + "sr_test_pdclick_dump.txt", "pdclick");
    }
}

} // namespace ui_portable

#endif // SR_ENABLE_TEST_HOOKS
