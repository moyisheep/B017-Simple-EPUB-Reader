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
