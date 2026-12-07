// C1：从 HostContract.cpp 拆出的标签控制器（逻辑等价，lambda→自由函数）。
#include "HostInternal.h"
#include "../Book/TextUtil.h"

#include <algorithm>

namespace ui_portable {

// R3：统一书身份键。同一本书的不同写法（相对/绝对、正反斜杠、大小写）必须
// 落到同一键，否则 loaded/去重判定逐字节比较失败，切标签退化为全量重开。
std::string book_identity_key(const std::string& path) {
    if (path.empty()) return {};
    std::error_code ec;
    std::filesystem::path p = bookutil::os_path(path);
    std::filesystem::path abs = std::filesystem::absolute(p, ec);
    if (ec) abs = p;
    ec.clear();
    std::filesystem::path canon = std::filesystem::weakly_canonical(abs, ec);
    std::filesystem::path norm = (ec ? abs : canon).lexically_normal();
    std::string s = norm.generic_u8string();
#ifdef _WIN32
    // Windows 路径大小写不敏感：ASCII 折叠即可覆盖盘符/常见路径差异。
    for (char& c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
#endif
    return s;
}

// R3：TabState → 下标（当前标签下标不单独维护，读时反查单一真源）。
int tab_index_of(const TabState* ts) {
    if (!ts) return -1;
    for (size_t i = 0; i < g_host.tabStates.size(); ++i)
        if (g_host.tabStates[i].get() == ts) return static_cast<int>(i);
    return -1;
}

// A-2：把单一真源 TabState 投影成编排视图（只读；不持有书/文档副本）。
// ready = 旧快路径判定 loaded && doc && book，满足即可零重建激活。
uitabs::View make_tab_view() {
    uitabs::View v;
    v.tabs.reserve(g_host.tabStates.size());
    for (const auto& ts : g_host.tabStates)
        v.tabs.push_back({ts->identityKey,
                          ts->loaded && ts->doc && ts->book != nullptr});
    v.active = tab_index_of(g_host.active);
    v.openGen = g_host.openGeneration.current();
    if (!g_host.openPendingPath.empty())
        v.pendingKey = book_identity_key(g_host.openPendingPath);
    return v;
}

// ---- 方案 A：per-tab TabState 生命周期 ----
// tabStates 是标签的唯一真源（路径/标题/身份键/已载/位置/偏好全在 TabState）；
// 切换标签=重指 g_host.active，不存在可失配的平行数组。
static TabState* tab_state_at(int idx) {
    if (idx < 0 || idx >= static_cast<int>(g_host.tabStates.size())) return nullptr;
    return g_host.tabStates[static_cast<size_t>(idx)].get();
}

// R3：登记新标签（路径/标题/身份键一次写全），返回下标。
static int tab_state_add(const std::string& path) {
    auto ts = std::make_unique<TabState>();
    ts->path = path;
    ts->title = fs_filename_u8(path);
    ts->identityKey = book_identity_key(path);
    g_host.tabStates.push_back(std::move(ts));
    return static_cast<int>(g_host.tabStates.size()) - 1;
}

static void tab_add_page(const TabState& ts) {
    if (!g_host.tabs) return;
    g_host.tabs->AddPage(new wxPanel(g_host.tabs),
                         wxString::FromUTF8(ts.title), false);
}

// 方案 A3：per-book 阅读设置快照随标签存取。viewPrefs 已迁 TabState（每标签
// 一份），但 g_cfg 的镜像键（reading_continuous/page_mode/layout_mode 等）是
// 全局的——切标签时若不重镜像，pg_*/scroll 链路会沿用上一标签的模式。
static void tab_mirror_reading_cfg() {
    if (!g_host.active) return;
    if (!g_host.active->viewPrefsLoaded) return;
    const auto& vp = g_host.active->viewPrefs;
    g_cfg.reading_layout_mode = vp.layout_mode;
    g_cfg.reading_two_page = vp.two_page;
    g_cfg.reading_vertical = vp.vertical;
    g_cfg.reading_fxl_dual = vp.fxl_dual;
    g_cfg.reading_continuous = vp.continuous;
    g_cfg.page_mode = vp.continuous ? 0 : 1;
}

static void tab_state_activate(int idx) {
    TabState* ts = tab_state_at(idx);
    g_host.active = ts ? ts : &g_host.defaultTab;
    // A2：预排版池随标签切换（旧池状态保存，新池载入全局镜像）。
    rebind_pl_globals(pl_pool_for(ts ? idx : -1));
    // P1a：阅读模式随标签恢复。偏好按书分节持久化（[reading_view_<hash>]），
    // 且仅在用户经 setter 改过（dirty）时落盘，未加载标签重载读到该书自己的模式，
    // 不会被活跃标签覆写。已加载标签直接用其 TabState 内存快照重镜像 g_cfg，不重读磁盘。
    if (g_host.active->viewPrefsLoaded) {
        tab_mirror_reading_cfg();
    }
}

void tabs_rebuild_impl(const std::vector<std::string>& paths) {
    g_host.tabStates.clear();
    g_host.active = &g_host.defaultTab;
    if (g_host.tabs) {
        g_host.suppressTabEvent = true;
        g_host.tabs->DeleteAllPages();
        g_host.suppressTabEvent = false;
    }
    for (const auto& p : paths) {
        tab_state_add(p);
        tab_add_page(*g_host.tabStates.back());
    }
    if (!paths.empty()) {
        tab_state_activate(0);
        open_book(g_host.tabStates.front()->path);
    }
}

int tabs_add_instance_impl(const std::string& p) {
    const auto plan = uitabs::plan_add(make_tab_view(), book_identity_key(p));
    if (plan.kind == uitabs::AddKind::Existing) return plan.existing;
    if (plan.kind != uitabs::AddKind::Created) return -1;
    const int idx = tab_state_add(p);
    tab_add_page(*g_host.tabStates[static_cast<size_t>(idx)]);
    return idx;
}

bool tabs_switch_impl(int idx) {
    const auto plan = uitabs::plan_switch(make_tab_view(), idx);
    if (plan.kind == uitabs::SwitchKind::Invalid) return false;
    try {
        // P1a：先把旧标签的阅读偏好按书分节落盘（仅 dirty 时写，见 snapshot_save_active），再切池/重指。
        snapshot_save_active();
        if (g_recorder) g_recorder->flushAsync();
        // 方案 A：切标签=重指 active 到该标签的 TabState。
        tab_state_activate(idx);
        TabState* ts = g_host.active;
        // 已加载标签：文档/JS 引擎/位置/渲染对象全在 TabState 保活，
        // 零重建零脚本重跑——只恢复渲染目标与视口，不重走 open_book。
        if (plan.kind == uitabs::SwitchKind::Fast) {
            if (g_host.tabs && g_host.tabs->GetSelection() != idx) {
                g_host.suppressTabEvent = true;
                g_host.tabs->SetSelection(idx);
                g_host.suppressTabEvent = false;
            }
            // 恢复该标签的离屏渲染目标到共享画布尺寸。
            if (g_host.canvas && ts->target) {
                const wxSize sz = g_host.canvas->GetClientSize();
                if (sz.GetWidth() > 0 && sz.GetHeight() > 0) {
                    ts->target->begin(sz.GetWidth(), sz.GetHeight());
                    ts->target->end();
                    if (ts->container)
                        ts->container->set_viewport(sz.GetWidth(), sz.GetHeight());
                }
            }
            // 位置（cur_spine/scroll_y）常驻 TabState，无需从平行数组回填。
            tab_mirror_reading_cfg();   // A3：阅读模式镜像随标签恢复
            // R3-2：目录树是控件级共享资源，切标签后仍停在上本书；按本标签的
            // 书重建整树（懒模型/展开状态一并切换），再同步当前章选中。
            toc_rebuild_tree(ts->book, ts->path, nullptr);
            invalidate_base_frame();
            invalidate_hover_cache();
            // 离屏目标 begin() 会清屏，必须重绘当前文档（文档/排版缓存均在
            // TabState，命中缓存不重建文档，远轻于 open_book）。
            render_current_chapter();
            sync_nav();
            return true;
        }
        // 未加载标签才走 open_book（异步；loaded 由 apply_open_book 置位）。
        return open_book(ts->path);
    } catch (const std::exception& e) {
        // 切换链路逃逸异常在此收敛，不再冒泡到 wx 主循环弹模态异常框
        // （旧版该模态泵会重入开书/排版，叠加成栈溢出）。
        // P1b：静默吞异常改为可观测记录（SR_DEBUG>=1 落 sr_obs.log + 面包屑），
        // 便于复盘“切标签失败但无提示”的现场。
        obs::log(1, std::string("tabs_switch failed idx=") + std::to_string(idx) + " : " + e.what());
        obs::crumb("tabs_switch", e.what());
        return false;
    } catch (...) {
        obs::log(1, std::string("tabs_switch failed idx=") + std::to_string(idx) + " : unknown exception");
        obs::crumb("tabs_switch", "unknown exception");
        return false;
    }
}

void tabs_close_impl(int idx) {
    const auto plan = uitabs::plan_close(make_tab_view(), idx);
    if (!plan.valid) return;
    TabState* closing = tab_state_at(idx);
    const bool wasActive = plan.wasActive;
    // 关闭正在开书的标签：作废在途代际，否则回投会把已关闭标签重新登记复活。
    if (plan.cancelPending) {
        g_host.openGeneration.next();
        g_host.openBookBusy = false;
        g_host.openPendingPath.clear();
    }
    // 关闭前先把该标签的位置/偏好写回 recorder（此时指针仍有效；旧版先擦数组后
    // 再读 active 会用到已释放对象）。
    if (wasActive) snapshot_save_active();
    if (g_recorder) g_recorder->flushAsync();
    // 先 drop 该标签文档的 JS 引擎（引擎注册表按文档指针键控）。
    if (closing->doc) srjs2::drop(closing->doc.get());
    if (closing->contNextDoc) srjs2::drop(closing->contNextDoc.get());
    if (closing->contPrevDoc) srjs2::drop(closing->contPrevDoc.get());
    g_host.tabStates.erase(g_host.tabStates.begin() + idx);
    pl_pool_erase(idx);   // A2：该标签预排版池一并销毁
    if (g_host.tabs) {
        g_host.suppressTabEvent = true;
        g_host.tabs->DeletePage(idx);
        g_host.suppressTabEvent = false;
    }
    if (wasActive) {
        // 关闭的是当前标签：必须切到邻居（或回首页），否则宿主继续显示已关闭的书。
        g_host.active = &g_host.defaultTab;
        if (plan.nextIndex >= 0) {
            host::tabs_switch(plan.nextIndex);
        } else {
            rebind_pl_globals(pl_pool_for(-1));
            srjs2::drop(g_host.active->doc.get());
            g_host.active->doc.reset();
            g_host.active->contNextDoc.reset();
            g_host.active->contNextSpine = -1;
            g_host.active->contPrevDoc.reset();
            g_host.active->contPrevSpine = -1;
            prelayout_clear_all();
            g_host.active->hitOffsets.clear();
            g_host.active->findSel = -1;
            g_host.active->imageKeys.clear();
            g_host.active->imageIndex = -1;
            g_host.active->pendingHit = false;
            g_host.active->pendingHitOffset = 0;
            show_homepage();
        }
    }
    // 关闭非活跃标签时，active 指针不变、其下标由 tabStates 自动前移，无需维护。
    if (g_host.tabs && g_host.tabStates.size() <= 1 && g_host.tabs->IsShown()) {
        g_host.tabs->Hide();
        if (auto* par = g_host.tabs->GetParent()) par->Layout();
    }
}

int tabs_find_path_impl(const std::string& p) {
    const std::string key = book_identity_key(p);
    for (size_t i = 0; i < g_host.tabStates.size(); ++i)
        if (g_host.tabStates[i]->identityKey == key) return static_cast<int>(i);
    return -1;
}

} // namespace ui_portable
