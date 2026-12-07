// C1：从 HostContract.cpp 机械搬迁的目录面板/懒加载模块（纯搬迁，行为不变）。
#include "HostInternal.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace ui_portable {


// ---- A2：目录展开状态（按书）------------------------------------------------
// 书路径哈希做 [toc_state] 键，避免路径中的中文/分隔符污染 TOML bare key。
std::string toc_state_key(const std::string& book_path) {
    char buf[17];
    std::snprintf(buf, sizeof(buf), "%016llx",
                  static_cast<unsigned long long>(fnv1a64(book_path)));
    return std::string(buf);
}

// 节点稳定 id：href 优先（去锚点后仍可区分），缺则用 label。
std::string toc_node_key(const std::string& label, const std::string& href) {
    return href.empty() ? ("label:" + label) : href;
}

// ---- A3：目录树懒加载模型 ---------------------------------------------------
// 巨型目录（PDF 书签/大型合集）一次性 AppendItem 会阻塞首帧并占用内存。
// 小目录（≤ kTocLazyThreshold）维持整树构建；大目录只建根与“已展开/当前章”
// 路径，子项在首次展开时按模型补建（dummy 占位保证展开箭头），展开状态用
// 键集合记账，避免 flush 时全树扫描。
TocLazyModel g_tocLazy;

// 懒加载阈值；SR_TOC_LAZY_THRESHOLD 可下调以覆盖懒路径冒烟（0/未设 = 400）。
size_t toc_lazy_threshold() {
    static const size_t v = [] {
        const char* e = std::getenv("SR_TOC_LAZY_THRESHOLD");
        const int n = e ? std::atoi(e) : 0;
        return n > 0 ? static_cast<size_t>(n) : size_t(400);
    }();
    return v;
}

void toc_lazy_append(int ni) {
    if (!g_host.toc || ni < 0 || ni >= static_cast<int>(g_tocLazy.nodes.size())) return;
    TocLazyNode& n = g_tocLazy.nodes[static_cast<size_t>(ni)];
    if (n.item.IsOk()) return;
    wxTreeItemId parentItem = g_host.toc->GetRootItem();
    if (n.parent >= 0) {
        toc_lazy_append(n.parent);
        parentItem = g_tocLazy.nodes[static_cast<size_t>(n.parent)].item;
        if (!parentItem.IsOk()) parentItem = g_host.toc->GetRootItem();
    }
    n.item = g_host.toc->AppendItem(parentItem, wxString::FromUTF8(n.label.c_str()),
                                    -1, -1,
                                    new TocItemData(n.spine, n.key, n.href, n.toc_index, ni, false));
    if (n.spine >= 0) {
        if (static_cast<int>(g_host.active->tocBySpine.size()) <= n.spine)
            g_host.active->tocBySpine.resize(static_cast<size_t>(n.spine) + 1);
        // 同 spine 多个小节：保留首项作兜底，避免最后一项覆盖导致高亮漂移。
        if (!g_host.active->tocBySpine[static_cast<size_t>(n.spine)].IsOk())
            g_host.active->tocBySpine[static_cast<size_t>(n.spine)] = n.item;
    }
    if (!n.children.empty()) {
        g_host.toc->AppendItem(n.item, wxString(), -1, -1,
                               new TocItemData(-1, {}, {}, -1, ni, true));
        n.hasDummy = true;
    }
}

void toc_lazy_fill(int ni) {
    if (!g_host.toc || ni < 0 || ni >= static_cast<int>(g_tocLazy.nodes.size())) return;
    TocLazyNode& n = g_tocLazy.nodes[static_cast<size_t>(ni)];
    if (!n.item.IsOk()) toc_lazy_append(ni);
    if (!n.item.IsOk()) return;
    if (n.hasDummy) {
        g_host.toc->DeleteChildren(n.item);
        n.hasDummy = false;
    }
    for (int ci : n.children) toc_lazy_append(ci);
}

void toc_lazy_materialize_all(int ni) {
    if (ni < 0 || ni >= static_cast<int>(g_tocLazy.nodes.size())) return;
    toc_lazy_append(ni);
    toc_lazy_fill(ni);
    const std::vector<int> kids = g_tocLazy.nodes[static_cast<size_t>(ni)].children;
    for (int ci : kids) toc_lazy_materialize_all(ci);
}

// 建出根到 ni 的路径并逐级展开；expandSelf=false 时目标项本身保持折叠。
void toc_lazy_reveal(int ni, bool expandSelf) {
    if (!g_host.toc || ni < 0 || ni >= static_cast<int>(g_tocLazy.nodes.size())) return;
    std::vector<int> path;
    for (int p = ni; p >= 0; p = g_tocLazy.nodes[static_cast<size_t>(p)].parent)
        path.push_back(p);
    for (auto it = path.rbegin(); it != path.rend(); ++it) {
        const int cur = *it;
        toc_lazy_append(cur);
        if (cur != ni || expandSelf) {
            toc_lazy_fill(cur);
            TocLazyNode& n = g_tocLazy.nodes[static_cast<size_t>(cur)];
            if (n.item.IsOk()) g_host.toc->Expand(n.item);
            if (!n.key.empty()) g_tocLazy.expandedKeys.insert(n.key);
        }
    }
}

// 当前阅读章的懒项：建出并展开祖先，返回可选中项（未映射返回空）。
wxTreeItemId toc_lazy_ensure_spine(int sid) {
    if (!g_tocLazy.active || !g_host.toc) return {};
    if (sid < 0 || sid >= static_cast<int>(g_tocLazy.spineFirst.size())) return {};
    const int ni = g_tocLazy.spineFirst[static_cast<size_t>(sid)];
    if (ni < 0) return {};
    toc_lazy_reveal(ni, false);
    return g_tocLazy.nodes[static_cast<size_t>(ni)].item;
}

// 扫描当前树（懒加载模型走展开键集合），按书写入 g_cfg.toc_state。
// 只在切书/退出调用（脏写节流），不在每次点击时落盘；键数/书数有界。
void flush_toc_state() {
    const std::string& path = g_host.tocStateBookPath;
    if (path.empty() || !g_host.toc) return;
    std::vector<std::string> expanded;
    if (g_tocLazy.active) {
        expanded.assign(g_tocLazy.expandedKeys.begin(), g_tocLazy.expandedKeys.end());
        std::sort(expanded.begin(), expanded.end());
    } else {
        auto walk = [&](auto&& self, const wxTreeItemId& parent) -> void {
            wxTreeItemIdValue cookie;
            for (wxTreeItemId ch = g_host.toc->GetFirstChild(parent, cookie);
                 ch.IsOk(); ch = g_host.toc->GetNextChild(parent, cookie)) {
                auto* d = dynamic_cast<TocItemData*>(g_host.toc->GetItemData(ch));
                if (d && !d->dummy && g_host.toc->ItemHasChildren(ch) &&
                    g_host.toc->IsExpanded(ch))
                    expanded.push_back(d->key);
                self(self, ch);
            }
        };
        walk(walk, g_host.toc->GetRootItem());
    }
    if (expanded.size() > kTocStateMaxKeys)
        expanded.resize(kTocStateMaxKeys);
    const std::string key = toc_state_key(path);
    g_cfg.toc_state[key] = std::move(expanded);
    while (g_cfg.toc_state.size() > kTocStateMaxBooks) {
        auto victim = g_cfg.toc_state.begin();
        if (victim->first == key) {
            ++victim;
            if (victim == g_cfg.toc_state.end()) break;
        }
        g_cfg.toc_state.erase(victim);
    }
    g_cfg.save_global();
}

void toggle_toc(bool show) {
    if (!g_host.splitter || !g_host.toc || !g_host.canvasWrap) return;
    if (show && !g_host.splitter->IsSplit()) {
        g_host.toc->Show();
        g_host.splitter->SplitVertically(g_host.toc, g_host.canvasWrap, 220);
    } else if (!show && g_host.splitter->IsSplit()) {
        g_host.splitter->Unsplit(g_host.toc);
    }
}

// ---- moved from wx_portable_host.cpp line 4608 ----
void apply_toc_visibility() {
    const bool inBook = g_host.active->book != nullptr;
    toggle_toc(inBook && g_cfg.displayTOC);
    if (g_host.vscroll) g_host.vscroll->Show(inBook && g_cfg.displayScrollBar);
}

// ---- moved from wx_portable_host.cpp line 4614 ----
void refresh_toc_visibility() { apply_toc_visibility(); }

// ---- 章内目录项定位 ----------------------------------------------------------
// 多个目录项映射到同一 spine（章内 §1/§2… 小节）时，按当前视口锚点选择：
// 取锚点 Y 最后一个 <= scroll_y 的项。旧实现用 tocBySpine[spine]（写入时最后
// 一项覆盖），会把 §1 高亮成该章最后一个小节（如 §7）。
namespace {
std::string fragment_of_href(const std::string& href) {
    const size_t p = href.find('#');
    return p == std::string::npos ? std::string() : href.substr(p + 1);
}
void collect_anchor_ys(const litehtml::element::ptr& el,
                       std::unordered_map<std::string, float>& out) {
    if (!el) return;
    const char* id = el->get_attr("id");
    if (id && *id) out.emplace(id, static_cast<float>(el->get_placement().y));
    const char* nm = el->get_attr("name");
    if (nm && *nm) out.emplace(nm, static_cast<float>(el->get_placement().y));
    for (const auto& ch : el->children()) collect_anchor_ys(ch, out);
}
}

wxTreeItemId toc_item_for_viewport() {
    if (!g_host.toc || !g_host.active->doc) return {};
    const int sid = g_host.active->cur_spine;
    if (sid < 0) return {};

    std::unordered_map<std::string, float> anchorY;
    collect_anchor_ys(g_host.active->doc->root(), anchorY);

    const float y = g_host.active->scroll_y;
    wxTreeItemId best, first;
    float bestY = -1.0f, firstY = 0.0f;
    std::function<void(const wxTreeItemId&)> walk = [&](const wxTreeItemId& parent) {
        wxTreeItemIdValue cookie;
        for (wxTreeItemId ch = g_host.toc->GetFirstChild(parent, cookie);
             ch.IsOk(); ch = g_host.toc->GetNextChild(parent, cookie)) {
            auto* d = dynamic_cast<TocItemData*>(g_host.toc->GetItemData(ch));
            if (d && !d->dummy && d->spine_idx == sid) {
                const std::string frag = fragment_of_href(d->href);
                const auto it = frag.empty() ? anchorY.end() : anchorY.find(frag);
                if (it != anchorY.end()) {
                    if (!first.IsOk() || it->second < firstY) { first = ch; firstY = it->second; }
                    // +2px 容差：滚动落在标题底边时仍归入该小节。
                    if (it->second <= y + 2.0f && it->second >= bestY) {
                        best = ch;
                        bestY = it->second;
                    }
                }
            }
            if (g_host.toc->ItemHasChildren(ch)) walk(ch);
        }
    };
    walk(g_host.toc->GetRootItem());
    if (best.IsOk()) return best;
    if (first.IsOk()) return first;   // 视口在首个锚点上方
    if (sid < static_cast<int>(g_host.active->tocBySpine.size()) &&
        g_host.active->tocBySpine[static_cast<size_t>(sid)].IsOk())
        return g_host.active->tocBySpine[static_cast<size_t>(sid)];
    return {};
}

std::string toc_chapter_label_for_viewport() {
    wxTreeItemId it = toc_item_for_viewport();
    if (!it.IsOk() || !g_host.toc) return {};
    const wxTreeItemId root = g_host.toc->GetRootItem();
    wxTreeItemId top = it;
    for (;;) {
        const wxTreeItemId p = g_host.toc->GetItemParent(top);
        if (!p.IsOk() || p == root) break;
        top = p;
    }
    return g_host.toc->GetItemText(top).utf8_string();
}

} // namespace ui_portable
