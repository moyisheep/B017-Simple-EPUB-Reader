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
    // 注：sr_test_scroll.txt 的唯一处理器在上方（步数 + 每步 dy）。这里曾有一个只读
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
