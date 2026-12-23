// SIMP-34 重构：TestHooks.cpp 的 poll_test_hooks_body() 按区段拆分（纯机械搬移）。
// 本文件承载原 body 的第 1/4 段，块顺序与原文一致；没有任何逻辑改动。
#include "TestHooksSupport.h"

#if defined(SR_ENABLE_TEST_HOOKS) && SR_ENABLE_TEST_HOOKS

namespace ui_portable {

void poll_hooks_part1(const std::string& dir)
{
    std::error_code hookEc;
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
        // SIMP-83 取证钩子：按「统计页点章行」的调用序走一遍——open_book(路径) 之后
        // 立刻 nav_go_anchor(目标章)，再等书就绪，报落点。第 1 行 = 书路径，第 2 行 =
        // 目标 spine（-1 = 只开书不跳，作「继续阅读仍恢复上次位置」的对照臂），
        // 第 3 行 = 等待毫秒（默认 3000）。结果写 sr_test_openjump_done.txt。
        if (std::filesystem::exists(dir + "sr_test_openjump.txt")) {
            std::string path, spineTok, settleTok;
            {
                std::ifstream f(dir + "sr_test_openjump.txt");
                std::getline(f, path);
                std::getline(f, spineTok);
                std::getline(f, settleTok);
            }
            for (std::string* s : { &path, &spineTok, &settleTok })
                while (!s->empty() && (s->back() == '\r' || s->back() == '\n')) s->pop_back();
            std::filesystem::remove(dir + "sr_test_openjump.txt", hookEc);
            if (!path.empty()) {
                const int req = spineTok.empty() ? -1 : std::atoi(spineTok.c_str());
                const int settleMs = settleTok.empty() ? 3000 : std::atoi(settleTok.c_str());
                const int curBefore = g_host.active ? g_host.active->cur_spine : -2;
                const bool hadBook = g_host.active && g_host.active->book != nullptr;
                const auto t0 = std::chrono::steady_clock::now();
                const bool accepted = open_book(path);
                const double openRetMs = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - t0).count();
                if (req >= 0) nav_go_anchor(req, 0.0);
                const bool deferred = g_host.pendingNavJump.valid;
                const int curAtNav = g_host.active ? g_host.active->cur_spine : -2;
                double readyMs = -1.0;
                const auto tReady0 = std::chrono::steady_clock::now();
                for (int i = 0; i < settleMs / 10 && wxTheApp; ++i) {
                    wxTheApp->Yield(true);
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    if (g_host.active && g_host.active->book && !g_host.openBookBusy &&
                        g_host.active->doc_h > 1.0f) {
                        readyMs = std::chrono::duration<double, std::milli>(
                            std::chrono::steady_clock::now() - tReady0).count();
                        break;
                    }
                }
                // 就绪后再走一小段：排版采纳与锚点恢复都可能晚一拍。
                for (int i = 0; i < 40 && wxTheApp; ++i) {
                    wxTheApp->Yield(true);
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                int curAfter = -2, spineCount = -1;
                double scroll = -1.0, docH = -1.0;
                bool isTarget = false;
                if (g_host.active) {
                    curAfter = g_host.active->cur_spine;
                    scroll = static_cast<double>(g_host.active->scroll_y);
                    docH = static_cast<double>(g_host.active->doc_h);
                    if (g_host.active->book) {
                        spineCount = static_cast<int>(g_host.active->book->get_spine().size());
                        isTarget = book_identity_key(g_host.active->book->get_book_path()) ==
                                   book_identity_key(path);
                    }
                }
                if (FILE* f = plat::fopen_utf8(dir + "sr_test_openjump_done.txt", "wb")) {
                    std::fprintf(f,
                                 "req=%d cur_before=%d had_book=%d accepted=%d open_ret_ms=%.1f "
                                 "deferred=%d cur_at_nav=%d ready_ms=%.1f cur_after=%d "
                                 "spine_count=%d scroll=%.1f doc_h=%.1f is_target=%d pending_left=%d\n",
                                 req, curBefore, hadBook ? 1 : 0, accepted ? 1 : 0, openRetMs,
                                 deferred ? 1 : 0, curAtNav, readyMs, curAfter, spineCount,
                                 scroll, docH, isTarget ? 1 : 0,
                                 g_host.pendingNavJump.valid ? 1 : 0);
                    std::fclose(f);
                }
            }
        }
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
                       << " paint_full=" << w.paint_full << " paint_repeat=" << w.paint_repeat << '\n';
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
        // 统计页 PNG：第 1 行输出路径，第 2 行滚动偏移，第 3 行页码（0 概览/1 书目/2 章节/3 节律），
        // 第 4..6 行可选：书目序号（>=0 打开章节页）/ 排序列（1 标题 2 占比 3 时长 4 开书 5 均单次 6 最后）/ 1 降序 0 升序。
        if (std::filesystem::exists(dir + "sr_test_statspage.txt")) {
            std::string out, scroll, page, bookIdx, sortCol, sortDesc, curBook, winW, winH, curRow;
            { std::ifstream f(dir + "sr_test_statspage.txt");
              std::getline(f, out); std::getline(f, scroll); std::getline(f, page);
              std::getline(f, bookIdx); std::getline(f, sortCol); std::getline(f, sortDesc);
              std::getline(f, curBook); std::getline(f, winW); std::getline(f, winH);
              std::getline(f, curRow); }
            for (std::string* s : { &out, &scroll, &page, &bookIdx, &sortCol, &sortDesc,
                                    &curBook, &winW, &winH, &curRow })
                while (!s->empty() && (s->back() == '\r' || s->back() == '\n')) s->pop_back();
            std::filesystem::remove(dir + "sr_test_statspage.txt", hookEc);
            if (!out.empty())
                dump_stats_page_png(out, scroll.empty() ? 0 : std::atoi(scroll.c_str()),
                                    page.empty() ? 0 : std::atoi(page.c_str()),
                                    bookIdx.empty() ? -1 : std::atoi(bookIdx.c_str()),
                                    sortCol.empty() ? -1 : std::atoi(sortCol.c_str()),
                                    sortDesc.empty() ? -1 : std::atoi(sortDesc.c_str()),
                                    curBook,
                                    winW.empty() ? 0 : std::atoi(winW.c_str()),
                                    winH.empty() ? 0 : std::atoi(winH.c_str()),
                                    curRow.empty() ? -1 : std::atoi(curRow.c_str()));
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
        // 统计页缺陷批（SIMP-78）：书目行表 / 排序行序与命中 / 排序锚点 / 章节键盘焦点。
        // 无参数，存在即触发；结果写 sr_test_statsbugs_done.txt。
        if (std::filesystem::exists(dir + "sr_test_statsbugs.txt")) {
            std::filesystem::remove(dir + "sr_test_statsbugs.txt", hookEc);
            const std::string line = stats_win::bug_selftest();
            if (FILE* f = plat::fopen_utf8(dir + "sr_test_statsbugs_done.txt", "wb")) {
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
        // SIMP-79：书名回填插桩。第 1 行 = 渲染帧数（默认 120）。
        // 结果写 sr_test_statstitle_done.txt：frames / books / rows / lookups / meta_comparisons。
        if (std::filesystem::exists(dir + "sr_test_statstitle.txt")) {
            std::string frames;
            { std::ifstream f(dir + "sr_test_statstitle.txt"); std::getline(f, frames); }
            while (!frames.empty() && (frames.back() == '\r' || frames.back() == '\n'))
                frames.pop_back();
            std::filesystem::remove(dir + "sr_test_statstitle.txt", hookEc);
            const std::string line = stats_win::title_map_selftest(
                frames.empty() ? 120 : std::atoi(frames.c_str()));
            if (FILE* f = plat::fopen_utf8(dir + "sr_test_statstitle_done.txt", "wb")) {
                std::fwrite(line.data(), 1, line.size(), f);
                std::fclose(f);
            }
            std::printf("%s", line.c_str());
            std::fflush(stdout);
        }
    }
    {
        // SIMP-79：导出报表装配成本。第 1 行 = 书目数（默认 5000）。
        // 结果写 sr_test_statsexport_done.txt：books / rows / report_build_us。
        if (std::filesystem::exists(dir + "sr_test_statsexport.txt")) {
            std::string books;
            { std::ifstream f(dir + "sr_test_statsexport.txt"); std::getline(f, books); }
            while (!books.empty() && (books.back() == '\r' || books.back() == '\n'))
                books.pop_back();
            std::filesystem::remove(dir + "sr_test_statsexport.txt", hookEc);
            const std::string line = stats_win::export_build_selftest(
                books.empty() ? 5000 : std::atoi(books.c_str()));
            if (FILE* f = plat::fopen_utf8(dir + "sr_test_statsexport_done.txt", "wb")) {
                std::fwrite(line.data(), 1, line.size(), f);
                std::fclose(f);
            }
            std::printf("%s", line.c_str());
            std::fflush(stdout);
        }
    }
    {
        // SIMP-79：悬停重绘合并。第 1 行 = 横扫行数（默认 20）。
        // 结果写 sr_test_statshover_done.txt：rows / hover_changes / refresh_calls / elapsed_ms。
        if (std::filesystem::exists(dir + "sr_test_statshover.txt")) {
            std::string rows;
            { std::ifstream f(dir + "sr_test_statshover.txt"); std::getline(f, rows); }
            while (!rows.empty() && (rows.back() == '\r' || rows.back() == '\n'))
                rows.pop_back();
            std::filesystem::remove(dir + "sr_test_statshover.txt", hookEc);
            const std::string line = stats_win::hover_sweep_selftest(
                rows.empty() ? 20 : std::atoi(rows.c_str()));
            if (FILE* f = plat::fopen_utf8(dir + "sr_test_statshover_done.txt", "wb")) {
                std::fwrite(line.data(), 1, line.size(), f);
                std::fclose(f);
            }
            std::printf("%s", line.c_str());
            std::fflush(stdout);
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
            std::ofstream rf(dir + "sr_test_image_result.txt", std::ios::trunc);
            rf << "available=0\n";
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
            // 邻章文档未就绪时连续流把跨章余量挂在 contPendingScroll/contPendingG，
            // worker 回投后 stream_apply_pending() 才续上。立刻读数会让同一输入的
            // 落点随预排版到达时序变化（D2 实测 17/1/2 三种）。这里泵消息到挂起
            // 排空（上限 2 s）再落盘，读数才是这次输入的最终落点。
            if (!noYield && wxTheApp && g_host.active) {
                const auto tPend0 = std::chrono::steady_clock::now();
                while (g_host.active->contPendingScroll != 0.0 ||
                       g_host.active->contPendingG >= 0.0) {
                    if (std::chrono::duration<double, std::milli>(
                            std::chrono::steady_clock::now() - tPend0).count() > 2000.0)
                        break;
                    wxTheApp->Yield(true);
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                }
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
}

} // namespace ui_portable

#endif // SR_ENABLE_TEST_HOOKS
