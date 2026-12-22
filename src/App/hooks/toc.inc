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
