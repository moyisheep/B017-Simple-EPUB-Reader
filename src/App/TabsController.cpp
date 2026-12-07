// C1：从 HostContract.cpp 拆出的标签控制器（逻辑等价，lambda→自由函数）。
#include "HostInternal.h"

#include <algorithm>
#include <wx/filename.h>

namespace ui_portable {

// ---- 方案 A：per-tab TabState 生命周期 ----
// 与 tabPaths 同下标平行；切换标签=重指 g_host.active（零重建）。
static TabState* tab_state_at(int idx) {
    if (idx < 0 || idx >= static_cast<int>(g_host.tabStates.size())) return nullptr;
    return g_host.tabStates[static_cast<size_t>(idx)].get();
}
static void tab_state_ensure(int idx) {
    if (idx < 0) return;
    while (static_cast<int>(g_host.tabStates.size()) <= idx)
        g_host.tabStates.push_back(std::make_unique<TabState>());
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
        g_host.tabPaths.clear();
        g_host.tabScroll.clear();
        g_host.tabSpine.clear();
        g_host.tabLoaded.clear();
        g_host.tabPosKnown.clear();
        g_host.tabStates.clear();
        g_host.active = &g_host.defaultTab;
        if (g_host.tabs) {
            g_host.suppressTabEvent = true;
            g_host.tabs->DeleteAllPages();
            g_host.suppressTabEvent = false;
        }
        for (const auto& p : paths) {
            g_host.tabPaths.push_back(p);
            g_host.tabScroll.push_back(0.0f);
            g_host.tabSpine.push_back(0);
            g_host.tabLoaded.push_back(false);
            tab_state_ensure(static_cast<int>(g_host.tabPaths.size()) - 1);
            if (g_host.tabs) g_host.tabs->AddPage(new wxPanel(g_host.tabs),
                wxFileName(wxString::FromUTF8(p)).GetFullName(), false);
        }
        g_host.activeTab = paths.empty() ? -1 : 0;
        if (!paths.empty()) {
            tab_state_activate(0);
            open_book(paths.front());
        }
    }
int tabs_add_instance_impl(const std::string& p) {
        for (size_t i = 0; i < g_host.tabPaths.size(); ++i)
            if (g_host.tabPaths[i] == p) return static_cast<int>(i);
        if (static_cast<int>(g_host.tabPaths.size()) >= 8) return -1;
        g_host.tabPaths.push_back(p);
        g_host.tabScroll.push_back(0.0f);
        g_host.tabSpine.push_back(0);
        g_host.tabLoaded.push_back(false);
        tab_state_ensure(static_cast<int>(g_host.tabPaths.size()) - 1);
        if (g_host.tabs) g_host.tabs->AddPage(new wxPanel(g_host.tabs),
            wxFileName(wxString::FromUTF8(p)).GetFullName(), false);
        return static_cast<int>(g_host.tabPaths.size()) - 1;
    }
bool tabs_switch_impl(int idx) {
        if (idx < 0 || idx >= static_cast<int>(g_host.tabPaths.size())) return false;
        try {
            // P1a：先把旧标签的阅读偏好按书分节落盘（仅 dirty 时写，见 snapshot_save_active），再切池/重指。
            snapshot_save_active();
            if (g_recorder) g_recorder->flushAsync();
            // 方案 A：切标签=重指 active 到该标签的 TabState。
            tab_state_ensure(idx);
            tab_state_activate(idx);
            // 已加载标签：文档/JS 引擎/位置/渲染对象全在 TabState 保活，
            // 零重建零脚本重跑——只恢复渲染目标与视口，不重走 open_book。
            if (g_host.tabLoaded[idx] && g_host.active->doc && g_host.active->book) {
                g_host.activeTab = idx;
                if (g_host.tabs && g_host.tabs->GetSelection() != idx) {
                    g_host.suppressTabEvent = true;
                    g_host.tabs->SetSelection(idx);
                    g_host.suppressTabEvent = false;
                }
                // 恢复该标签的离屏渲染目标到共享画布尺寸。
                if (g_host.canvas && g_host.active->target) {
                    const wxSize sz = g_host.canvas->GetClientSize();
                    if (sz.GetWidth() > 0 && sz.GetHeight() > 0) {
                        g_host.active->target->begin(sz.GetWidth(), sz.GetHeight());
                        g_host.active->target->end();
                        if (g_host.active->container)
                            g_host.active->container->set_viewport(sz.GetWidth(), sz.GetHeight());
                    }
                }
                // 位置快照恢复（tabScroll/tabSpine 与 TabState 内 scroll_y 同源）。
                g_host.active->cur_spine = g_host.tabSpine[idx];
                g_host.active->scroll_y = g_host.tabScroll[idx];
                tab_mirror_reading_cfg();   // A3：阅读模式镜像随标签恢复
                invalidate_base_frame();
                invalidate_hover_cache();
                if (g_host.canvas) g_host.canvas->Refresh(false);
                sync_nav();
                return true;
            }
            if (!open_book(g_host.tabPaths[idx])) return false;
            g_host.tabLoaded[idx] = true;
            g_host.activeTab = idx;
            return true;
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
        if (idx < 0 || idx >= static_cast<int>(g_host.tabPaths.size())) return;
        const bool wasActive = (g_host.activeTab == idx);
        const std::string closedPath = g_host.tabPaths[idx];
        g_host.tabPosKnown.erase(closedPath);
        // 关闭正在开书的标签：作废在途代际，否则回投会把已关闭标签重新登记复活。
        if (!g_host.openPendingPath.empty() && g_host.openPendingPath == closedPath) {
            g_host.openGeneration.next();
            g_host.openBookBusy = false;
            g_host.openPendingPath.clear();
        }
        g_host.tabPaths.erase(g_host.tabPaths.begin() + idx);
        g_host.tabScroll.erase(g_host.tabScroll.begin() + idx);
        g_host.tabSpine.erase(g_host.tabSpine.begin() + idx);
        g_host.tabLoaded.erase(g_host.tabLoaded.begin() + idx);
        // 方案 A：销毁该标签的 TabState（书/文档/JS 引擎随 unique_ptr 释放）。
        if (idx < static_cast<int>(g_host.tabStates.size())) {
            // 先 drop 该标签文档的 JS 引擎（引擎注册表按文档指针键控）。
            if (auto* ts = tab_state_at(idx)) {
                if (ts->doc) srjs2::drop(ts->doc.get());
                if (ts->contNextDoc) srjs2::drop(ts->contNextDoc.get());
                if (ts->contPrevDoc) srjs2::drop(ts->contPrevDoc.get());
            }
            g_host.tabStates.erase(g_host.tabStates.begin() + idx);
        }
        pl_pool_erase(idx);   // A2：该标签预排版池一并销毁
        if (g_host.tabs) {
            g_host.suppressTabEvent = true;
            g_host.tabs->DeletePage(idx);
            g_host.suppressTabEvent = false;
        }
        if (wasActive) {
            // 关闭的是当前标签：必须切到邻居（或回首页），否则宿主继续显示已关闭
            // 的书，且 activeTab=-1 让后续位置快照写不进任何标签。
            g_host.activeTab = -1;
            snapshot_save_active();          // 关闭书的阅读位置仍写回 recorder
            if (g_recorder) g_recorder->flushAsync();
            if (!g_host.tabPaths.empty()) {
                const int next = (std::min)(idx, static_cast<int>(g_host.tabPaths.size()) - 1);
                host::tabs_switch(next);
            } else {
                g_host.active = &g_host.defaultTab;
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
        } else if (g_host.activeTab > idx) {
            --g_host.activeTab;
            tab_state_activate(g_host.activeTab);
        }
        if (g_host.tabs && g_host.tabPaths.size() <= 1 && g_host.tabs->IsShown()) {
            g_host.tabs->Hide();
            if (auto* par = g_host.tabs->GetParent()) par->Layout();
        }
    }
int tabs_find_path_impl(const std::string& p) {
        for (size_t i = 0; i < g_host.tabPaths.size(); ++i)
            if (g_host.tabPaths[i] == p) return static_cast<int>(i);
        return -1;
    }

} // namespace ui_portable
