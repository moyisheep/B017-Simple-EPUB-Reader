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
        // B8 冒烟钩子：字体族对话框（独立 SR_SETTINGS_DIR 隔离，不触达真实设置库）。
        if (std::filesystem::exists(dir + "sr_test_font.txt")) {
            std::filesystem::remove(dir + "sr_test_font.txt", hookEc);
            show_font_dialog();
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
