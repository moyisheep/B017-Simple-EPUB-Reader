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
        if (std::filesystem::exists(dir + "sr_test_image.txt")) {
            std::filesystem::remove(dir + "sr_test_image.txt", hookEc);
            show_image_dialog();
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


 
 
 
 
 
 
 
 
/
/
 
点
图
全
屏
取
证
：
<
x
>
 
<
y
>
（
画
布
客
户
区
）
→
 
命
中
判
定
明
细
 
+
 
真
打
开
一
次
。


 
 
 
 
 
 
 
 
/
/
 
三
个
门
必
须
分
别
可
见
，
否
则
「
点
了
没
反
应
」
分
不
清
是
翻
页
模
式
、
无
图
键
表
还
是
没
命
中
。


 
 
 
 
 
 
 
 
i
f
 
(
s
t
d
:
:
f
i
l
e
s
y
s
t
e
m
:
:
e
x
i
s
t
s
(
d
i
r
 
+
 
"
s
r
_
t
e
s
t
_
i
m
g
p
i
c
k
.
t
x
t
"
)
)
 
{


 
 
 
 
 
 
 
 
 
 
 
 
i
n
t
 
x
 
=
 
0
,
 
y
 
=
 
0
;


 
 
 
 
 
 
 
 
 
 
 
 
{
 
s
t
d
:
:
i
f
s
t
r
e
a
m
 
f
(
d
i
r
 
+
 
"
s
r
_
t
e
s
t
_
i
m
g
p
i
c
k
.
t
x
t
"
)
;
 
i
f
 
(
f
)
 
f
 
>
>
 
x
 
>
>
 
y
;
 
}


 
 
 
 
 
 
 
 
 
 
 
 
s
t
d
:
:
f
i
l
e
s
y
s
t
e
m
:
:
r
e
m
o
v
e
(
d
i
r
 
+
 
"
s
r
_
t
e
s
t
_
i
m
g
p
i
c
k
.
t
x
t
"
,
 
h
o
o
k
E
c
)
;


 
 
 
 
 
 
 
 
 
 
 
 
s
t
d
:
:
o
f
s
t
r
e
a
m
 
r
f
(
d
i
r
 
+
 
"
s
r
_
t
e
s
t
_
i
m
g
p
i
c
k
_
r
e
s
u
l
t
.
t
x
t
"
,
 
s
t
d
:
:
i
o
s
:
:
t
r
u
n
c
)
;


 
 
 
 
 
 
 
 
 
 
 
 
P
o
r
t
a
b
l
e
C
o
n
t
a
i
n
e
r
*
 
p
c
 
=
 
a
c
t
i
v
e
_
d
o
c
_
c
o
n
t
a
i
n
e
r
(
)
;


 
 
 
 
 
 
 
 
 
 
 
 
c
o
n
s
t
 
s
t
d
:
:
s
i
z
e
_
t
 
k
e
y
s
 
=
 
p
c
 
?
 
p
c
-
>
i
m
a
g
e
_
k
e
y
s
(
)
.
s
i
z
e
(
)
 
:
 
0
;


 
 
 
 
 
 
 
 
 
 
 
 
c
o
n
s
t
 
i
n
t
 
i
d
x
 
=
 
i
m
g
_
c
l
i
c
k
_
i
n
d
e
x
_
a
t
(
x
,
 
y
)
;


 
 
 
 
 
 
 
 
 
 
 
 
r
f
 
<
<
 
"
k
e
y
s
=
"
 
<
<
 
k
e
y
s
 
<
<
 
"
 
c
l
i
c
k
T
u
r
n
=
"
 
<
<
 
(
i
m
g
_
c
l
i
c
k
_
t
u
r
n
_
a
c
t
i
v
e
(
)
 
?
 
1
 
:
 
0
)


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
<
<
 
"
 
i
d
x
=
"
 
<
<
 
i
d
x
 
<
<
 
s
t
d
:
:
e
n
d
l
;


 
 
 
 
 
 
 
 
 
 
 
 
i
f
 
(
i
d
x
 
>
=
 
0
)
 
{


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
o
p
e
n
_
i
m
a
g
e
_
v
i
e
w
e
r
(
i
d
x
)
;


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
r
f
 
<
<
 
"
o
p
e
n
e
d
=
1
"
 
<
<
 
s
t
d
:
:
e
n
d
l
;


 
 
 
 
 
 
 
 
 
 
 
 
}
 
e
l
s
e
 
{


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
r
f
 
<
<
 
"
o
p
e
n
e
d
=
0
"
 
<
<
 
s
t
d
:
:
e
n
d
l
;


 
 
 
 
 
 
 
 
 
 
 
 
}


 
 
 
 
 
 
 
 
}


 
 
 
 
}
 
 
 
 
{


 
 
 
 
 
 
 
 
/
/
 
锚
点
就
地
预
览
取
证
：
<
h
r
e
f
-
n
e
e
d
l
e
>
 
<
m
o
v
e
s
>


 
 
 
 
 
 
 
 
/
/
 
 
 
*
 
向
该
链
接
中
心
连
发
 
N
 
次
 
M
O
T
I
O
N
（
走
与
真
实
鼠
标
完
全
相
同
的
绑
定
链
路
）
；


 
 
 
 
 
 
 
 
/
/
 
 
 
*
 
等
 
d
w
e
l
l
（
4
0
0
 
m
s
）
后
读
取
 
t
o
o
l
t
i
p
 
状
态
与
缓
存
计
数
。


 
 
 
 
 
 
 
 
/
/
 
判
据
用
法
：
同
一
个
 
i
d
 
连
发
 
5
0
 
次
，
h
o
v
e
r
F
i
n
d
（
s
e
l
e
c
t
_
o
n
e
 
次
数
）
必
须
仍
是
 
1
。


 
 
 
 
 
 
 
 
i
f
 
(
s
t
d
:
:
f
i
l
e
s
y
s
t
e
m
:
:
e
x
i
s
t
s
(
d
i
r
 
+
 
"
s
r
_
t
e
s
t
_
h
o
v
e
r
.
t
x
t
"
)
)
 
{


 
 
 
 
 
 
 
 
 
 
 
 
s
t
d
:
:
s
t
r
i
n
g
 
n
e
e
d
l
e
;


 
 
 
 
 
 
 
 
 
 
 
 
i
n
t
 
m
o
v
e
s
 
=
 
1
;


 
 
 
 
 
 
 
 
 
 
 
 
{


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
s
t
d
:
:
i
f
s
t
r
e
a
m
 
f
(
d
i
r
 
+
 
"
s
r
_
t
e
s
t
_
h
o
v
e
r
.
t
x
t
"
)
;


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
f
 
>
>
 
n
e
e
d
l
e
 
>
>
 
m
o
v
e
s
;


 
 
 
 
 
 
 
 
 
 
 
 
}


 
 
 
 
 
 
 
 
 
 
 
 
s
t
d
:
:
f
i
l
e
s
y
s
t
e
m
:
:
r
e
m
o
v
e
(
d
i
r
 
+
 
"
s
r
_
t
e
s
t
_
h
o
v
e
r
.
t
x
t
"
,
 
h
o
o
k
E
c
)
;


 
 
 
 
 
 
 
 
 
 
 
 
s
t
d
:
:
o
f
s
t
r
e
a
m
 
r
f
(
d
i
r
 
+
 
"
s
r
_
t
e
s
t
_
h
o
v
e
r
_
r
e
s
u
l
t
.
t
x
t
"
,
 
s
t
d
:
:
i
o
s
:
:
t
r
u
n
c
)
;


 
 
 
 
 
 
 
 
 
 
 
 
l
i
t
e
h
t
m
l
:
:
e
l
e
m
e
n
t
:
:
p
t
r
 
h
i
t
;


 
 
 
 
 
 
 
 
 
 
 
 
i
f
 
(
g
_
h
o
s
t
.
a
c
t
i
v
e
 
&
&
 
g
_
h
o
s
t
.
a
c
t
i
v
e
-
>
d
o
c
)
 
{


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
s
t
d
:
:
f
u
n
c
t
i
o
n
<
v
o
i
d
(
c
o
n
s
t
 
l
i
t
e
h
t
m
l
:
:
e
l
e
m
e
n
t
:
:
p
t
r
&
)
>
 
f
i
n
d
 
=


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
[
&
]
(
c
o
n
s
t
 
l
i
t
e
h
t
m
l
:
:
e
l
e
m
e
n
t
:
:
p
t
r
&
 
e
l
)
 
{


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
i
f
 
(
!
e
l
 
|
|
 
h
i
t
)
 
r
e
t
u
r
n
;


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
c
o
n
s
t
 
c
h
a
r
*
 
h
r
e
f
 
=
 
e
l
-
>
g
e
t
_
a
t
t
r
(
"
h
r
e
f
"
)
;


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
i
f
 
(
h
r
e
f
 
&
&
 
n
e
e
d
l
e
.
s
i
z
e
(
)
 
&
&


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
s
t
d
:
:
s
t
r
i
n
g
(
h
r
e
f
)
.
f
i
n
d
(
n
e
e
d
l
e
)
 
!
=
 
s
t
d
:
:
s
t
r
i
n
g
:
:
n
p
o
s
)
 
{


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
h
i
t
 
=
 
e
l
;


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
r
e
t
u
r
n
;


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
}


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
i
f
 
(
n
e
e
d
l
e
.
e
m
p
t
y
(
)
 
&
&
 
h
r
e
f
 
&
&
 
*
h
r
e
f
)
 
{
 
h
i
t
 
=
 
e
l
;
 
r
e
t
u
r
n
;
 
}


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
f
o
r
 
(
c
o
n
s
t
 
a
u
t
o
&
 
c
 
:
 
e
l
-
>
c
h
i
l
d
r
e
n
(
)
)
 
f
i
n
d
(
c
)
;


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
}
;


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
f
i
n
d
(
g
_
h
o
s
t
.
a
c
t
i
v
e
-
>
d
o
c
-
>
r
o
o
t
(
)
)
;


 
 
 
 
 
 
 
 
 
 
 
 
}


 
 
 
 
 
 
 
 
 
 
 
 
i
f
 
(
!
h
i
t
)
 
{


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
r
f
 
<
<
 
"
a
n
c
h
o
r
s
=
0
"
 
<
<
 
s
t
d
:
:
e
n
d
l
;


 
 
 
 
 
 
 
 
 
 
 
 
}
 
e
l
s
e
 
{


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
c
o
n
s
t
 
l
i
t
e
h
t
m
l
:
:
p
o
s
i
t
i
o
n
 
p
o
s
 
=
 
h
i
t
-
>
g
e
t
_
p
l
a
c
e
m
e
n
t
(
)
;


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
c
o
n
s
t
 
s
e
l
:
:
V
i
e
w
M
a
p
p
i
n
g
 
v
m
 
=
 
c
u
r
r
e
n
t
_
v
i
e
w
_
m
a
p
p
i
n
g
(
)
;


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
c
o
n
s
t
 
s
e
l
:
:
P
o
i
n
t
 
c
p
 
=
 
s
e
l
:
:
d
o
c
_
t
o
_
c
l
i
e
n
t
(
p
o
s
.
x
 
+
 
p
o
s
.
w
i
d
t
h
 
/
 
2
,


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
p
o
s
.
y
 
+
 
p
o
s
.
h
e
i
g
h
t
 
/
 
2
,
 
v
m
)
;


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
c
o
n
s
t
 
w
x
P
o
i
n
t
 
a
t
(
s
t
a
t
i
c
_
c
a
s
t
<
i
n
t
>
(
c
p
.
x
)
,
 
s
t
a
t
i
c
_
c
a
s
t
<
i
n
t
>
(
c
p
.
y
)
)
;


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
f
o
r
 
(
i
n
t
 
i
 
=
 
0
;
 
i
 
<
 
m
o
v
e
s
;
 
+
+
i
)
 
{


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
w
x
M
o
u
s
e
E
v
e
n
t
 
m
v
(
w
x
E
V
T
_
M
O
T
I
O
N
)
;


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
m
v
.
S
e
t
P
o
s
i
t
i
o
n
(
a
t
)
;


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
g
_
h
o
s
t
.
c
a
n
v
a
s
-
>
G
e
t
E
v
e
n
t
H
a
n
d
l
e
r
(
)
-
>
P
r
o
c
e
s
s
E
v
e
n
t
(
m
v
)
;


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
}


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
w
x
M
i
l
l
i
S
l
e
e
p
(
5
2
0
)
;
 
 
 
 
 
 
 
 
 
 
/
/
 
让
 
d
w
e
l
l
 
定
时
器
有
机
会
触
发


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
i
f
 
(
w
x
T
h
e
A
p
p
)
 
w
x
T
h
e
A
p
p
-
>
Y
i
e
l
d
(
t
r
u
e
)
;


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
w
x
M
i
l
l
i
S
l
e
e
p
(
6
0
)
;


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
i
f
 
(
w
x
T
h
e
A
p
p
)
 
w
x
T
h
e
A
p
p
-
>
Y
i
e
l
d
(
t
r
u
e
)
;


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
r
f
 
<
<
 
"
a
n
c
h
o
r
s
=
1
"


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
<
<
 
"
 
h
r
e
f
=
"
 
<
<
 
(
h
i
t
-
>
g
e
t
_
a
t
t
r
(
"
h
r
e
f
"
)
 
?
 
h
i
t
-
>
g
e
t
_
a
t
t
r
(
"
h
r
e
f
"
)
 
:
 
"
"
)


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
<
<
 
"
 
m
o
v
e
s
=
"
 
<
<
 
m
o
v
e
s


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
<
<
 
"
 
t
i
p
S
h
o
w
n
=
"
 
<
<
 
(
(
g
_
h
o
s
t
.
t
o
o
l
t
i
p
 
&
&
 
g
_
h
o
s
t
.
t
o
o
l
t
i
p
-
>
I
s
S
h
o
w
n
(
)
)
 
?
 
1
 
:
 
0
)


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
<
<
 
"
 
t
i
p
L
e
n
=
"
 
<
<
 
g
_
h
o
s
t
.
t
o
o
l
t
i
p
P
e
n
d
i
n
g
.
s
i
z
e
(
)


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
<
<
 
"
 
i
s
I
m
a
g
e
=
"
 
<
<
 
(
g
_
h
o
s
t
.
t
o
o
l
t
i
p
I
s
I
m
a
g
e
 
?
 
1
 
:
 
0
)


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
<
<
 
"
 
h
o
v
e
r
H
i
t
=
"
 
<
<
 
h
o
v
e
r
_
t
e
x
t
_
c
a
c
h
e
_
h
i
t
(
)


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
<
<
 
"
 
h
o
v
e
r
M
i
s
s
=
"
 
<
<
 
h
o
v
e
r
_
t
e
x
t
_
c
a
c
h
e
_
m
i
s
s
(
)


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
<
<
 
"
 
h
o
v
e
r
F
i
n
d
=
"
 
<
<
 
h
o
v
e
r
_
t
e
x
t
_
s
e
l
e
c
t
_
o
n
e
_
c
a
l
l
s
(
)


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
<
<
 
"
 
l
a
y
o
u
t
U
i
=
"
 
<
<
 
u
i
_
l
a
y
o
u
t
_
c
o
u
n
t
(
)


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
<
<
 
s
t
d
:
:
e
n
d
l
;


 
 
 
 
 
 
 
 
 
 
 
 
}


 
 
 
 
 
 
 
 
}


 
 
 
 
}


 
 
 
 
{


 
 
 
 
 
 
 
 
/
/
 
点
图
全
屏
取
证
：
<
x
>
 
<
y
>
（
画
布
客
户
区
）
→
 
命
中
判
定
明
细
 
+
 
真
打
开
一
次
。


 
 
 
 
 
 
 
 
/
/
 
三
个
门
必
须
分
别
可
见
，
否
则
「
点
了
没
反
应
」
分
不
清
是
翻
页
模
式
、
无
图
键
表
还
是
没
命
中
。


 
 
 
 
 
 
 
 
i
f
 
(
s
t
d
:
:
f
i
l
e
s
y
s
t
e
m
:
:
e
x
i
s
t
s
(
d
i
r
 
+
 
"
s
r
_
t
e
s
t
_
i
m
g
p
i
c
k
.
t
x
t
"
)
)
 
{


 
 
 
 
 
 
 
 
 
 
 
 
i
n
t
 
x
 
=
 
0
,
 
y
 
=
 
0
;


 
 
 
 
 
 
 
 
 
 
 
 
{
 
s
t
d
:
:
i
f
s
t
r
e
a
m
 
f
(
d
i
r
 
+
 
"
s
r
_
t
e
s
t
_
i
m
g
p
i
c
k
.
t
x
t
"
)
;
 
i
f
 
(
f
)
 
f
 
>
>
 
x
 
>
>
 
y
;
 
}


 
 
 
 
 
 
 
 
 
 
 
 
s
t
d
:
:
f
i
l
e
s
y
s
t
e
m
:
:
r
e
m
o
v
e
(
d
i
r
 
+
 
"
s
r
_
t
e
s
t
_
i
m
g
p
i
c
k
.
t
x
t
"
,
 
h
o
o
k
E
c
)
;


 
 
 
 
 
 
 
 
 
 
 
 
s
t
d
:
:
o
f
s
t
r
e
a
m
 
r
f
(
d
i
r
 
+
 
"
s
r
_
t
e
s
t
_
i
m
g
p
i
c
k
_
r
e
s
u
l
t
.
t
x
t
"
,
 
s
t
d
:
:
i
o
s
:
:
t
r
u
n
c
)
;


 
 
 
 
 
 
 
 
 
 
 
 
P
o
r
t
a
b
l
e
C
o
n
t
a
i
n
e
r
*
 
p
c
 
=
 
a
c
t
i
v
e
_
d
o
c
_
c
o
n
t
a
i
n
e
r
(
)
;


 
 
 
 
 
 
 
 
 
 
 
 
c
o
n
s
t
 
s
t
d
:
:
s
i
z
e
_
t
 
k
e
y
s
 
=
 
p
c
 
?
 
p
c
-
>
i
m
a
g
e
_
k
e
y
s
(
)
.
s
i
z
e
(
)
 
:
 
0
;


 
 
 
 
 
 
 
 
 
 
 
 
c
o
n
s
t
 
i
n
t
 
i
d
x
 
=
 
i
m
g
_
c
l
i
c
k
_
i
n
d
e
x
_
a
t
(
x
,
 
y
)
;


 
 
 
 
 
 
 
 
 
 
 
 
r
f
 
<
<
 
"
k
e
y
s
=
"
 
<
<
 
k
e
y
s
 
<
<
 
"
 
c
l
i
c
k
T
u
r
n
=
"
 
<
<
 
(
i
m
g
_
c
l
i
c
k
_
t
u
r
n
_
a
c
t
i
v
e
(
)
 
?
 
1
 
:
 
0
)


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
<
<
 
"
 
i
d
x
=
"
 
<
<
 
i
d
x
 
<
<
 
s
t
d
:
:
e
n
d
l
;


 
 
 
 
 
 
 
 
 
 
 
 
i
f
 
(
i
d
x
 
>
=
 
0
)
 
{


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
o
p
e
n
_
i
m
a
g
e
_
v
i
e
w
e
r
(
i
d
x
)
;


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
r
f
 
<
<
 
"
o
p
e
n
e
d
=
1
"
 
<
<
 
s
t
d
:
:
e
n
d
l
;


 
 
 
 
 
 
 
 
 
 
 
 
}
 
e
l
s
e
 
{


 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
 
r
f
 
<
<
 
"
o
p
e
n
e
d
=
0
"
 
<
<
 
s
t
d
:
:
e
n
d
l
;


 
 
 
 
 
 
 
 
 
 
 
 
}


 
 
 
 
 
 
 
 
}


 
 
 
 
}
