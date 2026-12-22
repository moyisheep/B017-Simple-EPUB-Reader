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
