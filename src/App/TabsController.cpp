// C1：从 HostContract.cpp 拆出的标签控制器（逻辑等价，lambda→自由函数）。
#include "HostInternal.h"

#include <algorithm>
#include <wx/filename.h>

namespace ui_portable {

void tabs_rebuild_impl(const std::vector<std::string>& paths) {
        g_host.tabPaths.clear();
        g_host.tabScroll.clear();
        g_host.tabSpine.clear();
        g_host.tabLoaded.clear();
        g_host.tabPosKnown.clear();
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
            if (g_host.tabs) g_host.tabs->AddPage(new wxPanel(g_host.tabs),
                wxFileName(wxString::FromUTF8(p)).GetFullName(), false);
        }
        g_host.activeTab = paths.empty() ? -1 : 0;
        if (!paths.empty()) open_book(paths.front());
    }
int tabs_add_instance_impl(const std::string& p) {
        for (size_t i = 0; i < g_host.tabPaths.size(); ++i)
            if (g_host.tabPaths[i] == p) return static_cast<int>(i);
        if (static_cast<int>(g_host.tabPaths.size()) >= 8) return -1;
        g_host.tabPaths.push_back(p);
        g_host.tabScroll.push_back(0.0f);
        g_host.tabSpine.push_back(0);
        g_host.tabLoaded.push_back(false);
        if (g_host.tabs) g_host.tabs->AddPage(new wxPanel(g_host.tabs),
            wxFileName(wxString::FromUTF8(p)).GetFullName(), false);
        return static_cast<int>(g_host.tabPaths.size()) - 1;
    }
bool tabs_switch_impl(int idx) {
        if (idx < 0 || idx >= static_cast<int>(g_host.tabPaths.size())) return false;
        try {
            snapshot_save_active();
            if (g_recorder) g_recorder->flushAsync();
            if (!open_book(g_host.tabPaths[idx])) return false;
            g_host.tabLoaded[idx] = true;
            g_host.activeTab = idx;
            return true;
        } catch (const std::exception&) {
            // 切换链路逃逸异常在此收敛，不再冒泡到 wx 主循环弹模态异常框
            // （旧版该模态泵会重入开书/排版，叠加成栈溢出）。
            return false;
        } catch (...) {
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
                srjs2::drop(g_host.doc.get());
                g_host.doc.reset();
                g_host.contNextDoc.reset();
                g_host.contNextSpine = -1;
                g_host.contPrevDoc.reset();
                g_host.contPrevSpine = -1;
                prelayout_clear_all();
                g_host.hitOffsets.clear();
                g_host.findSel = -1;
                g_host.imageKeys.clear();
                g_host.imageIndex = -1;
                g_host.pendingHit = false;
                g_host.pendingHitOffset = 0;
                show_homepage();
            }
        } else if (g_host.activeTab > idx) {
            --g_host.activeTab;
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
