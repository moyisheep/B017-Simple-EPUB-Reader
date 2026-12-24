// SIMP-34 重构：TestHooks.cpp 的 poll_test_hooks_body() 按区段拆分（纯机械搬移）。
// 本文件承载原 body 的第 4/4 段，块顺序与原文一致；没有任何逻辑改动。
#include "TestHooksSupport.h"
#include "HostContract.h"
#include "NoticePage.h"

#if defined(SR_ENABLE_TEST_HOOKS) && SR_ENABLE_TEST_HOOKS

namespace ui_portable {

void poll_hooks_part4(const std::string& dir)
{
    std::error_code hookEc;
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
        // 画布底部提示带取证（2026-12-22 拍板 C）：
        //   sr_test_toast.txt 第 1 行 = 消息文本（空 = 默认探针消息）；第 2 行 = wheel(0/1)
        // wheel=1 时在提示带中心派发一次滚轮事件，用来证明「提示带不吃事件」。
        if (std::filesystem::exists(dir + "sr_test_toast.txt")) {
            std::string text = "probe toast message";
            int wheel = 0, asErr = 0;
            {
                std::ifstream f(dir + "sr_test_toast.txt");
                if (f) {
                    std::getline(f, text);
                    f >> wheel;
                    f >> asErr;              // 第 3 行（可缺省）= 1 ⇒ 走错误档
                }
            }
            std::filesystem::remove(dir + "sr_test_toast.txt", hookEc);
            while (!text.empty() && (text.back() == 13 || text.back() == 10)) text.pop_back();
            if (text.empty()) text = "probe toast message";
            std::ofstream rf(dir + "sr_test_toast_result.txt", std::ios::trunc);
            // 走公共入口：反臂开关 SR_TOAST_TO_STATUS=1 时才写状态栏
            if (asErr) set_status_error(text); else set_status_text(text);
            if (wxTheApp) wxTheApp->Yield(true);
            if (g_host.canvas) {
                g_host.canvas->Refresh(false);
                wxTheApp->Yield(true);
            }
            const float scrollBefore = g_host.active ? g_host.active->scroll_y : -1.0f;
            const int spineBefore = g_host.active ? g_host.active->cur_spine : -1;
            int wheelSent = 0;
            if (wheel && g_host.canvas) {
                const int cx = toast_band_x() + toast_band_w() / 2;
                const int cy = toast_band_y() + toast_band_h() / 2;
                g_host.canvas->SetFocus();   // 滚轮走焦点链，先确保画布有焦点
                wxMouseEvent ev(wxEVT_MOUSEWHEEL);
                ev.SetEventObject(g_host.canvas);
                ev.SetPosition(wxPoint(cx, cy));
                ev.m_wheelRotation = -120;      // 向下滚（老 wx 无 setter）
                ev.m_wheelDelta = 120;
                g_host.canvas->GetEventHandler()->ProcessEvent(ev);
                ++wheelSent;
                for (int i = 0; i < 5; ++i) { wxTheApp->Yield(true); wxMilliSleep(30); }
            }
            const float scrollAfter = g_host.active ? g_host.active->scroll_y : -1.0f;
            const int spineAfter = g_host.active ? g_host.active->cur_spine : -1;
            const char* e_legacy = std::getenv("SR_TOAST_TO_STATUS");
            rf << "legacyEnv=[" << (e_legacy ? e_legacy : "(unset)") << "] "
               << "toast=[" << toast_text() << "] active=" << (toast_active() ? 1 : 0)
               << " rect=" << toast_band_x() << "," << toast_band_y() << ","
               << toast_band_w() << "," << toast_band_h()
               << " px=" << (toast_band_w() * toast_band_h())
               << " remain=" << toast_remaining_ms()
               << " err=" << (toast_is_error() ? 1 : 0)
               << " wheelSent=" << wheelSent
               << " scrollBefore=" << scrollBefore << " scrollAfter=" << scrollAfter
               << " spineBefore=" << spineBefore << " spineAfter=" << spineAfter
               << " spineDelta=" << (spineAfter - spineBefore)
               << " scrollDelta=" << (scrollAfter - scrollBefore) << "\n";
            if (g_host.statusRow)
                rf << "layout=[" << g_host.statusRow->LastDiag() << "]" << "\n";
            rf << "done=1\n";
        }
    }
    {
        // 状态栏「字段」菜单入口取证（菜单栏 视图 ▸ 状态栏字段… 走同一个 opener）。
        // 判据：弹层 shown=1、根行数 ≥ 1；PNG 落在同目录，供人工核对 14 项勾选态。
        if (std::filesystem::exists(dir + "sr_test_status_fields_menu.txt")) {
            std::filesystem::remove(dir + "sr_test_status_fields_menu.txt", hookEc);
            std::ofstream rf(dir + "sr_test_status_fields_menu_result.txt", std::ios::trunc);
            show_status_fields_menu();
            if (wxTheApp) wxTheApp->Yield(true);
            rf << "live=[" << uimenu::live_state() << "]";
            uimenu::save_probe((dir + "menu_fields.png").c_str());
            rf << "png=" << (dir + "menu_fields.png") << "\n";
            rf << "done=1\n";
        }
    }
    {
        // 状态栏整条位图取证（2026-12-22 重叠/并集重画实验）：本机没有桌面抓图，
        // 状态栏又是 wx 子窗口、不进画布合成，所以用同一套绘制代码离屏渲染到位图。
        // 输入：第 1 行 = 文件名；第 2 行 = clean(1 抑制瞬时消息)；第 3 行 = hoverY
        //      （>=0 时先把目录打开并在该 y 上派发一次 MOTION，制造瞬时消息）。
        if (std::filesystem::exists(dir + "sr_test_status_png.txt")) {
            std::string name = "bar.png";
            int clean = 0, hoverY = -1;
            {
                std::ifstream f(dir + "sr_test_status_png.txt");
                if (f) {
                    std::getline(f, name);
                    f >> clean >> hoverY;
                }
            }
            std::filesystem::remove(dir + "sr_test_status_png.txt", hookEc);
            while (!name.empty() && (name.back() == 13 || name.back() == 10)) name.pop_back();
            std::ofstream rf(dir + "sr_test_status_png_result.txt", std::ios::trunc);
            if (hoverY >= 0) {
                toggle_toc(true);
                if (wxTheApp) wxTheApp->Yield(true);
                if (g_host.toc && g_host.toc->IsShown()) {
                    wxMouseEvent ev(wxEVT_MOTION);
                    ev.SetEventObject(g_host.toc);
                    ev.SetPosition(wxPoint(g_host.toc->FromDIP(60), g_host.toc->FromDIP(hoverY)));
                    g_host.toc->GetEventHandler()->ProcessEvent(ev);
                    if (wxTheApp) wxTheApp->Yield(true);
                }
            }
            bool ok = false;
            std::string path;
            if (g_host.statusRow) {
                wxBitmap bmp;
                if (g_host.statusRow->RenderToBitmap(bmp, g_host.statusRow->GetClientSize(),
                                                    clean != 0)) {
                    wxImage img = bmp.ConvertToImage();
                    path = dir + name;
                    ok = img.IsOk() && img.SaveFile(wxString::FromUTF8(path.c_str()),
                                                    wxBITMAP_TYPE_PNG);
                }
            }
            rf << "ok=" << (ok ? 1 : 0) << " clean=" << clean << " hoverY=" << hoverY
               << " path=" << path << "\n";
            if (g_host.statusRow)
                rf << "chapter=[" << g_host.statusRow->ChapterText() << "] layout=["
                   << g_host.statusRow->LastDiag() << "]\n";
            rf << "done=1\n";
        }
    }
    {
        // 目录悬停不得改写状态栏（2026-12-22 用户实测「悬停目录行，状态栏左区先闪出
        // 该行标题再恢复」）。判据（可证伪）：打开目录 → 在某一行上停留 n 次 MOTION，
        // 期间每 gapMs 采样一次状态栏左区文本（瞬时区 = ChapterText），**所有采样值必须
        // 恒定且等于悬停前的值**。SR_TOC_HOVER_STATUS=1 把旧写入装回时，必须出现 >1 种取值。
        // 输入：yDip n gapMs（默认 40 20 50）；输出 sr_test_toc_hover_result.txt。
        if (std::filesystem::exists(dir + "sr_test_toc_hover.txt")) {
            int yDip = 40, n = 20, gapMs = 50;
            {
                std::ifstream f(dir + "sr_test_toc_hover.txt");
                if (f) f >> yDip >> n >> gapMs;
            }
            std::filesystem::remove(dir + "sr_test_toc_hover.txt", hookEc);
            if (n <= 0) n = 20;
            if (gapMs < 0) gapMs = 0;
            std::ofstream rf(dir + "sr_test_toc_hover_result.txt", std::ios::trunc);
            toggle_toc(true);
            if (wxTheApp) wxTheApp->Yield(true);
            const std::string pre = g_host.statusRow ? g_host.statusRow->ChapterText() : "";
            std::vector<std::string> seen;
            int moves = 0;
            for (int i = 0; i < n; ++i) {
                if (g_host.toc && g_host.toc->IsShown()) {
                    wxMouseEvent ev(wxEVT_MOTION);
                    ev.SetEventObject(g_host.toc);
                    // 两行之间来回 8 DIP，模拟在同一个目录行上停留（不动则没有 MOTION）
                    ev.SetPosition(wxPoint(g_host.toc->FromDIP(60),
                                           g_host.toc->FromDIP(yDip + (i % 2) * 4)));
                    g_host.toc->GetEventHandler()->ProcessEvent(ev);
                    ++moves;
                }
                if (wxTheApp) wxTheApp->Yield(true);
                if (gapMs > 0) wxMilliSleep(static_cast<unsigned long>(gapMs));
                if (wxTheApp) wxTheApp->Yield(true);
                const std::string cur = g_host.statusRow ? g_host.statusRow->ChapterText() : "";
                if (std::find(seen.begin(), seen.end(), cur) == seen.end()) seen.push_back(cur);
            }
            const std::string post = g_host.statusRow ? g_host.statusRow->ChapterText() : "";
            rf << "moves=" << moves << " samples=" << n << " gapMs=" << gapMs
               << " yDip=" << yDip << " tocShown="
               << (g_host.toc && g_host.toc->IsShown() ? 1 : 0) << "\n";
            rf << "pre=[" << pre << "] post=[" << post << "] distinct=" << seen.size() << "\n";
            for (const auto& v : seen) rf << "value=[" << v << "]" << "\n";
            const bool stable = seen.size() == 1 && seen[0] == pre;
            rf << "verdict=" << (stable ? "STATUS-STABLE" : "STATUS-WRITTEN") << "\n";
            rf << "done=1\n";
        }
    }
    {
        // 状态栏悬停判据（2026-12-22）：鼠标在状态栏上横向扫过时**不得**触发浮层
        // Show/Hide 循环。输入首行 = 横扫像素数（默认 200）；按 8 DIP 步长向状态栏
        // 派发 wxEVT_MOTION，逐次 Yield。输出浮层显示次数增量——判据是 delta=0。
        if (std::filesystem::exists(dir + "sr_test_status_hover.txt")) {
            int sweep = 200;
            {
                std::ifstream f(dir + "sr_test_status_hover.txt");
                if (f) f >> sweep;
            }
            std::filesystem::remove(dir + "sr_test_status_hover.txt", hookEc);
            if (sweep <= 0) sweep = 200;
            std::ofstream rf(dir + "sr_test_status_hover_result.txt", std::ios::trunc);
            const int before = tooltip_show_count();
            int moves = 0;
            if (g_host.statusRow) {
                const int yDip = std::max(1, g_host.statusRow->GetClientSize().GetHeight() / 2);
                const int stepDip = 8;
                for (int xD = 8; xD <= 8 + sweep; xD += stepDip) {
                    wxMouseEvent ev(wxEVT_MOTION);
                    ev.SetEventObject(g_host.statusRow);
                    ev.SetPosition(wxPoint(g_host.statusRow->FromDIP(xD), yDip));
                    g_host.statusRow->GetEventHandler()->ProcessEvent(ev);
                    ++moves;
                    if (wxTheApp) wxTheApp->Yield(true);
                }
            }
            const int after = tooltip_show_count();
            rf << "moves=" << moves << " sweepDip=" << sweep
               << " shows_before=" << before << " shows_after=" << after
               << " delta=" << (after - before)
               << " rowShown=" << (g_host.statusRow && g_host.statusRow->IsShown() ? 1 : 0)
               << "\n"
               << "verdict=" << ((after - before) == 0 ? "NO-FLICKER" : "FLICKER") << "\n";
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
                       // 卡片矩形取 Paint 里记录的落笔几何（不是按公式重算）：
                       // 「卡外墨迹 == 0」这条判据只有拿真实矩形才有意义。
                       << " card=" << home::panel().geom_card().x << ","
                       << home::panel().geom_card().y << ","
                       << home::panel().geom_card().width << ","
                       << home::panel().geom_card().height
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
        // 关于页 PNG：关于页是独立 modeless 对话框（不在画布里），整窗钩子抓不到；
        // 首行输出路径 / 第二行宽 / 第三行高（<=0 沿用对话框默认尺寸）。
        if (std::filesystem::exists(dir + "sr_test_aboutpage.txt")) {
            std::string out;
            int w = 0, h = 0;
            { std::ifstream f(dir + "sr_test_aboutpage.txt");
              std::getline(f, out); f >> w >> h; }
            while (!out.empty() && (out.back() == '\r' || out.back() == '\n')) out.pop_back();
            std::filesystem::remove(dir + "sr_test_aboutpage.txt", hookEc);
            if (!out.empty()) dump_about_page_png(out, w, h);
        }
        // 书籍特性页 PNG（SIMP-111）：与 aboutpage 同协议（路径 / 宽 / 高）。
        // 输出同目录旁 sr_test_bookinfo_result.txt（ok/bytes，证明落盘的新文件）。
        if (std::filesystem::exists(dir + "sr_test_bookinfo.txt")) {
            std::string out;
            int w = 0, h = 0;
            { std::ifstream f(dir + "sr_test_bookinfo.txt");
              std::getline(f, out); f >> w >> h; }
            while (!out.empty() && (out.back() == '\r' || out.back() == '\n')) out.pop_back();
            std::filesystem::remove(dir + "sr_test_bookinfo.txt", hookEc);
            bool ok = false;
            if (!out.empty()) ok = dump_book_info_page_png(out, w, h);
            std::ofstream rd(dir + "sr_test_bookinfo_result.txt", std::ios::trunc);
            if (rd) {
                std::error_code ec;
                const auto bytes = std::filesystem::exists(out, ec)
                    ? std::filesystem::file_size(out, ec) : 0;
                rd << "ok=" << (ok ? 1 : 0) << " bytes=" << bytes << " out=" << out << std::endl;
            }
        }
        // 合成结果取证：把顶层窗口表面（用户所见，含所有子窗底色）写成 PNG。
        // 首行 = 绝对输出路径。像素等价回归用：同一二进制跑 SR_PAINT_BGFILL=always / smart
        // 两个状态，逐字节比较必须相同。
        // SIMP-34 取证：把滚动取证环落盘（SR_TRACE_RING=1 才写）。
        if (std::filesystem::exists(dir + "sr_test_scroll_trace.txt")) {
            std::filesystem::remove(dir + "sr_test_scroll_trace.txt", hookEc);
            scroll_trace_dump(dir);
        }
        // SIMP-45 取证：只触发一次重画（不改位置、不失效缓存），用于「同位置对拍」。
        if (std::filesystem::exists(dir + "sr_test_repaint.txt")) {
            std::filesystem::remove(dir + "sr_test_repaint.txt", hookEc);
            const float before = g_host.active ? g_host.active->scroll_y : -1.0f;
            if (g_host.canvas) {
                g_host.canvas->Refresh(false);
                if (wxTheApp) wxTheApp->Yield(true);
            }
            const float after = g_host.active ? g_host.active->scroll_y : -1.0f;
            std::ofstream rd(dir + "sr_test_repaint_result.txt", std::ios::trunc);
            if (rd) rd << "before=" << before << " after=" << after
                       << " same=" << ((before == after) ? 1 : 0) << std::endl;
        }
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
        // 目录长标题揭示取证：浮层屏幕矩形 vs 面板矩形 vs 每个可见行矩形。
        // 三个数对应判据：相交面积和（必须 0）/ 浮层宽 / 面板宽。
        if (std::filesystem::exists(dir + "sr_test_toc_tipdump.txt")) {
            std::filesystem::remove(dir + "sr_test_toc_tipdump.txt", hookEc);
            std::ofstream rf(dir + "sr_test_toc_tipdump_result.txt", std::ios::trunc);
            if (rf && g_host.toc) {
                const wxRect tip = g_host.toc->TipScreenRectForProbe();
                const wxRect panel(g_host.toc->ClientToScreen(wxPoint(0, 0)), g_host.toc->GetClientSize());
                long overlap = 0;
                for (int r = 0; r < g_host.toc->RowCount(); ++r) {
                    const wxRect row(g_host.toc->ClientToScreen(wxPoint(0, g_host.toc->RowTopForProbe(r))),
                                     wxSize(g_host.toc->GetClientSize().x, g_host.toc->RowHeightForProbe(r)));
                    const wxRect in = tip.Intersect(row);
                    if (!in.IsEmpty()) overlap += static_cast<long>(in.width) * in.height;
                }
                rf << "tip_visible=" << (g_host.toc->TipVisible() ? 1 : 0)
                   << " tip=" << tip.x << "," << tip.y << "," << tip.width << "x" << tip.height
                   << " panel=" << panel.x << "," << panel.y << "," << panel.width << "x" << panel.height
                   << " overlap_px2=" << overlap
                   << " gap_to_panel=" << (tip.x - (panel.x + panel.width)) << "\n";
                rf << "sel=" << g_host.toc->SelectedNode() << "\n";
                rf.flush();
            }
        }
        // 目录滚动取证（吸顶判据）：请求文件首行 = 首行下标 top。
        // 回答「现在钉的是哪一行 + 它的 h/gap/标题 x」，与普通行对照即可判「同一栅格」。
        if (std::filesystem::exists(dir + "sr_test_toc_scroll.txt")) {
            int top = 0;
            { std::ifstream f(dir + "sr_test_toc_scroll.txt"); f >> top; }
            std::filesystem::remove(dir + "sr_test_toc_scroll.txt", hookEc);
            std::ofstream rf(dir + "sr_test_toc_scroll_result.txt", std::ios::trunc);
            if (rf && g_host.toc) {
                const int before = g_host.toc->ScrollTop();
                g_host.toc->ScrollToForProbe(top);
                if (wxTheApp) wxTheApp->Yield(true);
                const int pin = g_host.toc->PinnedRowForProbe();
                rf << "top_before=" << before << " top=" << g_host.toc->ScrollTop()
                   << " rows=" << g_host.toc->RowCount() << " pin=" << pin;
                if (pin >= 0) {
                    rf << " pin_top=" << g_host.toc->RowTopForProbe(pin)
                       << " pin_h=" << g_host.toc->RowHeightForProbe(pin)
                       << " pin_gap=" << g_host.toc->RowTopGapForProbe(pin)
                       << " pin_title_x=" << g_host.toc->RowPaintX(pin);
                }
                rf << " title_x=" << g_host.toc->TitleColXForProbe() << "\n";
                rf.flush();
            }
        }
        // 目录行缩进取证（逐行）：depth / label / **paint 时真实落笔的标题起点 x**（设备像素）。
        // 不用公式算的值：上一轮就是拿公式当证据才漏了「深层回弹」。
        if (std::filesystem::exists(dir + "sr_test_toc_rows.txt")) {
            std::filesystem::remove(dir + "sr_test_toc_rows.txt", hookEc);
            std::ofstream rf(dir + "sr_test_toc_rows_dump.txt", std::ios::trunc);
            if (rf && g_host.toc) {
                const int n = g_host.toc->RowPaintCount();
                for (int r = 0; r < n; ++r) {
                    rf << "row=" << r << " depth=" << g_host.toc->RowPaintDepth(r)
                       << " x=" << g_host.toc->RowPaintX(r)
                       << " label=" << g_host.toc->RowPaintLabel(r) << "\n";
                }
                rf << "rows=" << n << "\n";
                                // spec §12 栅格（逐行字号/字重/行高/L1 上距/编号列）：与绘制同源取值。
                rf << g_host.toc->ProbeRowGrid();
                rf << g_host.toc->ProbeTruncation();
                rf.flush();
            }
        }
        // 主页 chrome 残留定位：逐个隐藏 chrome 子窗，看哪个隐藏后残留消失。
        // 请求内容逗号分隔：menubar / statusbar / vscroll / toc；空 = 全部恢复显示。
        if (std::filesystem::exists(dir + "sr_test_chrome_hide.txt")) {
            std::string keys;
            { std::ifstream f(dir + "sr_test_chrome_hide.txt"); std::getline(f, keys); }
            std::filesystem::remove(dir + "sr_test_chrome_hide.txt", hookEc);
            while (!keys.empty() && (keys.back() == 0x0d || keys.back() == 0x0a)) keys.pop_back();
            const bool all = keys == "all";
            if (g_host.uiBar) g_host.uiBar->Show(!(all || keys.find("menubar") != std::string::npos));
            if (g_host.statusRow) g_host.statusRow->Show(!(all || keys.find("statusbar") != std::string::npos));
            if (g_host.vscroll) g_host.vscroll->Show(!(all || keys.find("vscroll") != std::string::npos));
            if (g_host.toc) g_host.toc->Show(!(all || keys.find("toc") != std::string::npos));
            std::ofstream rf(dir + "sr_test_chrome_hide_result.txt", std::ios::trunc);
            if (rf) rf << "keys=" << keys << " menubar=" << (g_host.uiBar ? (g_host.uiBar->IsShown() ? 1 : 0) : -1)
                       << " statusbar=" << (g_host.statusRow ? (g_host.statusRow->IsShown() ? 1 : 0) : -1)
                       << " vscroll=" << (g_host.vscroll ? (g_host.vscroll->IsShown() ? 1 : 0) : -1) << "\n";
            if (parent_frame()) parent_frame()->Refresh(false);
        }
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
                    else if (k == "esc") code = WXK_ESCAPE;   // Esc 两段判据：第一段只收浮层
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
                    // 跑马灯随 spec 废弃一并删除（决策表 toc_trunc：单行 + U+2026）。
                    rf << "row=" << row << " dur_ms=" << durMs << " mode=single_line" << (char)10;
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
                    rf << "mode=single_line"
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
        // 键：canvas（正文画布）/ toc（目录栏）/ vscroll（自绘纵向滚动条）/
        //     goto（跳转条）/ menubar（自绘顶栏）/ statusbar（自绘状态栏）。
        // 后两个是 SIMP-34「滚动时 chrome 不淡出」的判据入口：滚动中与静止各抓一帧，
        // 必须逐字节相同（改前淡出还在时会差）。
        // 位图按**设备像素**分配（DIP × 界面倍率），Blit 源尺寸仍传 DIP；按 DIP 分配
        // 会让 125% 下只截到左上 1/1.25——这是 ⑫/⑬ 两笔取证通道错的同一族。
        // 存在意义：滚动条拇指、目录栏这类独立子窗口此前没有任何真实界面证据。
        if (std::filesystem::exists(dir + "sr_test_window_png.txt")) {
            std::string key, name, extra;
            {
                std::ifstream f(dir + "sr_test_window_png.txt");
                std::getline(f, key);
                std::getline(f, name);
                std::getline(f, extra);
            }
            std::filesystem::remove(dir + "sr_test_window_png.txt", hookEc);
            for (std::string* s : { &key, &name })
                while (!s->empty() && (s->back() == '\r' || s->back() == '\n')) s->pop_back();
            wxWindow* win = nullptr;
            if (key == "canvas") win = g_host.canvas;
            else if (key == "toc") win = g_host.toc;
            else if (key == "vscroll") win = g_host.vscroll;
            else if (key == "goto") win = goto_window();
            else if (key == "menubar") win = g_host.uiBar;
            // 整帧（含主窗内的浮层子窗，如滚动条悬停带）：离屏合成走的是同一棵绘制树，
            // 所以这张图能把「浮层是否压到正文」按像素证据交出来。
            else if (key == "frame") win = g_host.vscroll ? wxGetTopLevelParent(g_host.vscroll) : nullptr;
            else if (key == "statusbar") win = g_host.statusRow;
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
                // 整帧取图时可要求「同时开着一个抬升层」：extra 里的 menu=<i> 先打开第 i 个
                // 顶级菜单（弹层是主窗子窗，会一起进这张帧），取完再收起。
                UiMenuBar* openedBar = nullptr;
                {
                    const size_t mp = extra.find("menu=");
                    if (mp != std::string::npos) {
                        openedBar = wxDynamicCast(g_host.uiBar, UiMenuBar);
                        if (openedBar) openedBar->OpenMenu(std::atoi(extra.c_str() + mp + 5));
                    }
                }
                // 自绘顶栏：mn=1 强制助记态（"文件(F)" + 字母下划线），缺省为常态。
                if (key == "menubar") {
                    if (auto* mb = dynamic_cast<UiMenuBar*>(win))
                        mb->SetMnemonicVisibleForProbe(extra.find("mn=1") != std::string::npos);
                }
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
                if (openedBar) openedBar->CloseMenu();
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
    {
        // SIMP-81：阅读会话取证。请求文件第 1 行 = 标签（可空）；结果**追加**一行
        // （脚本多轮取样，trunc 会把前几轮冲掉）。口径：rec_id 来自记录器、
        // 章名/spine 来自会话快照里绑定的标签——两者能对上才算「同源」。
        if (std::filesystem::exists(dir + "sr_test_recstate.txt")) {
            std::string label;
            {
                std::ifstream f(dir + "sr_test_recstate.txt");
                if (f) std::getline(f, label);
            }
            std::filesystem::remove(dir + "sr_test_recstate.txt", hookEc);
            while (!label.empty() && (label.back() == '\r' || label.back() == '\n'))
                label.pop_back();
            const ReadingSession s = reading_session_snapshot();
            std::ofstream rf(dir + "sr_test_recstate_result.txt", std::ios::app);
            const TabState* tab = s.tab;
            Book* bk = (tab && tab->book) ? tab->book.get() : nullptr;
            const std::string chapter =
                bk ? bk->get_chapter_name_by_id(tab->cur_spine) : std::string();
            const TabState* act = g_host.active;
            rf << "label=" << label
               << " rec_id=" << (g_recorder ? g_recorder->m_book_record.id : -1)
               << " rec_book=[" << (g_recorder ? basename_of(g_recorder->m_book_record.path) : std::string()) << "]"
               << " rec_total=" << (g_recorder ? g_recorder->m_book_record.totalTime : 0)
               << " rec_spine=" << (g_recorder ? g_recorder->m_book_record.lastSpineId : -1)
               << " sess_id=" << s.bookId << " sess_epoch=" << s.epoch
               << " sess_tab_idx=" << (tab ? tab_index_of(tab) : -1)
               << " sess_tab_active=" << ((tab && tab == act) ? 1 : 0)
               << " active_idx=" << tab_index_of(act)
               << " active_book=[" << ((act && act->book) ? basename_of(act->book->get_book_path()) : std::string()) << "]"
               << " cur_spine=" << (act ? act->cur_spine : -1)
               << " spine_count=" << ((act && act->book) ? static_cast<int>(act->book->get_spine().size()) : -1)
               << " chapter=[" << chapter << "]"
               << " active_chapter=[" << ((act && act->book) ? act->book->get_chapter_name_by_id(act->cur_spine) : std::string()) << "]"
               << " fg=" << (foreground_active() ? 1 : 0)
               << " last_tick_us=" << g_host.lastTickUs
               << " tabs=" << g_host.tabStates.size() << "\n";
            rf << "done=1\n";
        }
    }
    {
        // SIMP-97：阅读导航状态快照（End/滚轮/PgDn/锚点判据共用）。
        if (std::filesystem::exists(dir + "sr_test_navstate.txt")) {
            std::filesystem::remove(dir + "sr_test_navstate.txt", hookEc);
            std::ofstream rf(dir + "sr_test_navstate_done.txt", std::ios::trunc);
            TabState* a = g_host.active;
            std::uint32_t topOff = 0;
            const bool hasTop = a ? visible_top_text_offset(topOff) : false;
            if (rf && a) {
                const double vh = static_cast<double>(viewport_h_doc());
                rf << "font=" << g_cfg.font_size
                   << " line_height=" << g_cfg.line_height
                   << " doc_width=" << g_cfg.document_width
                   << " line_h=" << reading_line_h_doc()
                   << " wheel_base=" << wheel_notch_step_px()
                   << " cont=" << (continuous_active() ? 1 : 0)
                   << " paged=" << (pg_is_paged() ? 1 : 0)
                   << " spine=" << a->cur_spine
                   << " scroll=" << a->scroll_y
                   << " doc_h=" << a->doc_h
                   << " vh=" << vh
                   << " g=" << nav_global_now()
                   << " page=" << pg_current_page()
                   << " pages=" << pg_page_count()
                   << " top_char=" << (hasTop ? static_cast<long long>(topOff) : -1)
                   << " pending=" << (pl_current_pending() ? 1 : 0)
                   << "\n";
            }
        }
    }
    {
        // SIMP-97：排版变化走产品路径（host::* → reading_state_commit_and_redraw），
        // 等重排落地后写状态。格式：每行 `kind value`（font/line/width/margin）。
        if (std::filesystem::exists(dir + "sr_test_typo.txt")) {
            std::vector<std::pair<std::string, float>> cmds;
            {
                std::ifstream f(dir + "sr_test_typo.txt");
                std::string kind;
                float val = 0.0f;
                while (f >> kind >> val) cmds.push_back({kind, val});
            }
            std::filesystem::remove(dir + "sr_test_typo.txt", hookEc);
            for (const auto& c : cmds) {
                if (c.first == "font") host::font_size_step(c.second - static_cast<float>(g_cfg.font_size));
                else if (c.first == "line") host::line_spacing_preset(c.second);
                else if (c.first == "width") host::doc_width_step(c.second - static_cast<float>(g_cfg.document_width));
                else if (c.first == "margin") host::page_margin_preset(static_cast<int>(c.second));
                if (wxTheApp) wxTheApp->Yield(true);
                for (int i = 0; i < 500 && pl_current_pending() && wxTheApp; ++i) {
                    wxTheApp->Yield(true);
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                for (int i = 0; i < 60 && wxTheApp; ++i) {
                    wxTheApp->Yield(true);
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
            }
            std::filesystem::remove(dir + "sr_test_typo_done.txt", hookEc);
            { std::ofstream rf(dir + "sr_test_typo_done.txt", std::ios::trunc); rf << "done=1\n"; }
            std::ofstream rf(dir + "sr_test_navstate_done.txt", std::ios::trunc);
            TabState* a = g_host.active;
            std::uint32_t topOff = 0;
            const bool hasTop = a ? visible_top_text_offset(topOff) : false;
            if (rf && a) {
                const double vh = static_cast<double>(viewport_h_doc());
                rf << "font=" << g_cfg.font_size
                   << " line_height=" << g_cfg.line_height
                   << " doc_width=" << g_cfg.document_width
                   << " line_h=" << reading_line_h_doc()
                   << " wheel_base=" << wheel_notch_step_px()
                   << " cont=" << (continuous_active() ? 1 : 0)
                   << " paged=" << (pg_is_paged() ? 1 : 0)
                   << " spine=" << a->cur_spine
                   << " scroll=" << a->scroll_y
                   << " doc_h=" << a->doc_h
                   << " vh=" << vh
                   << " g=" << nav_global_now()
                   << " page=" << pg_current_page()
                   << " pages=" << pg_page_count()
                   << " top_char=" << (hasTop ? static_cast<long long>(topOff) : -1)
                   << " pending=" << (pl_current_pending() ? 1 : 0)
                   << "\n";
            }
        }
    }
    {
        // SIMP-81：同步落盘钩子（record_flush_now + recorder flush），供外部立刻读库行。
        if (std::filesystem::exists(dir + "sr_test_recflush.txt")) {
            std::filesystem::remove(dir + "sr_test_recflush.txt", hookEc);
            record_flush_now();
            if (g_recorder) g_recorder->flush();
            std::ofstream rf(dir + "sr_test_recflush_done.txt", std::ios::trunc);
            rf << "rec_id=" << (g_recorder ? g_recorder->m_book_record.id : -1) << "\n";
            rf << "done=1\n";
        }
    }
    {
        // SIMP-98：自绘提示页（错误页/空章页）取证。
        // sr_test_notice_png.txt：首行输出名（落 shots/），第二行可选 宽x高。
        if (std::filesystem::exists(dir + "sr_test_notice_png.txt")) {
            std::string name, geom;
            {
                std::ifstream f(dir + "sr_test_notice_png.txt");
                std::getline(f, name);
                std::getline(f, geom);
            }
            std::filesystem::remove(dir + "sr_test_notice_png.txt", hookEc);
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
                bool ok = false;
                {
                    wxBitmap bmp(pw, ph, 24);
                    if (bmp.IsOk()) {
                        wxMemoryDC mdc(bmp);
                        notice::panel().Paint(mdc, wxRect(0, 0, pw, ph), 0.0f, scale);
                        mdc.SelectObject(wxNullBitmap);
                        wxImage img = bmp.ConvertToImage();
                        ok = img.IsOk() && img.SaveFile(wxString::FromUTF8(out.c_str()),
                                                        wxBITMAP_TYPE_PNG);
                    }
                }
                const notice::Panel& np = notice::panel();
                std::ofstream rd(dir + "sr_test_notice_png_result.txt", std::ios::trunc);
                if (rd) {
                    rd << "ok=" << (ok ? 1 : 0) << " w=" << pw << " h=" << ph
                       << " scale=" << scale << " kind=" << np.data().kind
                       << " content_h=" << np.ContentHeight()
                       << " col_w=" << np.col_width()
                       << " ring=" << np.geom_ring().x << "," << np.geom_ring().y << ","
                       << np.geom_ring().width << "," << np.geom_ring().height
                       << " title_px=" << np.title_design_px() << " ring_px=" << np.ring_design_px()
                       << " btn_h=" << np.button_design_h()
                       << " title=" << np.geom_title().x << "," << np.geom_title().y << ","
                       << np.geom_title().width << "," << np.geom_title().height
                       << " body_lines=" << np.body_lines() << " path_lines=" << np.path_lines()
                       << " actions=" << np.action_count();
                    for (int i = 0; i < np.action_count(); ++i) {
                        const wxRect a = np.geom_action(i);
                        rd << " act" << i << "=" << a.x << "," << a.y << "," << a.width
                           << "," << a.height << ":" << np.data().actions[static_cast<size_t>(i)].label;
                    }
                    rd << " out=" << out;
                }
                if (!ok) { std::string why; shot_written(out, why); }
            }
        }
        // sr_test_notice_key.txt：每行一条 tab / shift-tab / enter / esc / dump。
        // 走真键盘事件（WXK_* → 画布 KEY_DOWN handler），逐条记录提示页状态。
        if (std::filesystem::exists(dir + "sr_test_notice_key.txt")) {
            std::vector<std::string> cmds;
            {
                std::ifstream f(dir + "sr_test_notice_key.txt");
                std::string line;
                while (std::getline(f, line)) {
                    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
                    if (!line.empty()) cmds.push_back(line);
                }
            }
            std::filesystem::remove(dir + "sr_test_notice_key.txt", hookEc);
            std::ofstream rf(dir + "sr_test_notice_key_done.txt", std::ios::trunc);
            for (const std::string& c : cmds) {
                int code = 0;
                bool shift = false;
                if (c == "tab") code = WXK_TAB;
                else if (c == "shift-tab") { code = WXK_TAB; shift = true; }
                else if (c == "enter") code = WXK_RETURN;
                else if (c == "esc") code = WXK_ESCAPE;
                if (code != 0 && g_host.canvas) {
                    wxKeyEvent ev(wxEVT_KEY_DOWN, code);
                    ev.SetEventObject(g_host.canvas);
                    if (shift) ev.m_flags |= wxMouseEvent::FL_SHIFT;
                    g_host.canvas->ProcessEvent(ev);
                    if (wxTheApp) wxTheApp->Yield(true);
                }
                if (rf) {
                    rf << "cmd=" << c
                       << " kind=" << (g_host.active ? g_host.active->noticePage : -1)
                       << " focus=" << notice::panel().Focus()
                       << " home=" << ((g_host.active && g_host.active->homeActive) ? 1 : 0)
                       << " book=" << ((g_host.active && g_host.active->book) ? 1 : 0)
                       << " err=" << ((g_host.active && !g_host.active->lastError.empty()) ? 1 : 0)
                       << "\n";
                    rf.flush();
                }
            }
            if (rf) rf << "done=1\n";
        }
        // sr_test_notice_timing.txt：首行路径；量从 open_book 到错误页状态就绪的毫秒数。
        if (std::filesystem::exists(dir + "sr_test_notice_timing.txt")) {
            std::string path;
            {
                std::ifstream f(dir + "sr_test_notice_timing.txt");
                std::getline(f, path);
            }
            while (!path.empty() && (path.back() == '\r' || path.back() == '\n')) path.pop_back();
            std::filesystem::remove(dir + "sr_test_notice_timing.txt", hookEc);
            const auto t0 = std::chrono::steady_clock::now();
            open_book(path);
            double ms = -1.0;
            for (int i = 0; i < 600; ++i) {
                if (g_host.active && g_host.active->noticePage == notice::kPageError) {
                    ms = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - t0).count();
                    break;
                }
                if (wxTheApp) wxTheApp->Yield(true);
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            std::ofstream rf(dir + "sr_test_notice_timing_done.txt", std::ios::trunc);
            if (rf) {
                rf << "ms=" << ms
                   << " kind=" << (g_host.active ? g_host.active->noticePage : -1)
                   << " book=" << ((g_host.active && g_host.active->book) ? 1 : 0)
                   << " err=" << ((g_host.active && !g_host.active->lastError.empty()) ? 1 : 0)
                   << " actions=" << notice::panel().action_count() << "\n";
            }
        }
        // sr_test_notice_legacy_html.txt：旧 HTML 错误页对照（首行 error/empty）。
        // 只供取证/行数对比；生产链路已全部改自绘。
        if (std::filesystem::exists(dir + "sr_test_notice_legacy_html.txt")) {
            std::string which;
            {
                std::ifstream f(dir + "sr_test_notice_legacy_html.txt");
                std::getline(f, which);
            }
            std::filesystem::remove(dir + "sr_test_notice_legacy_html.txt", hookEc);
            const std::string html = (which == "empty")
                ? compose_empty_chapter_html()
                : compose_error_html(g_host.active->lastFailure);
            std::ofstream f(dir + "sr_test_notice_legacy.html", std::ios::binary);
            if (f) f.write(html.data(), static_cast<std::streamsize>(html.size()));
        }
    }
}

} // namespace ui_portable

#endif // SR_ENABLE_TEST_HOOKS
