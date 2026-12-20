// 目录面板模块：目录栏自绘列表（批 6）的模型辅助、展开态持久化与视口锚点定位。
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

// 收集当前目录模型的展开节点写入 g_cfg.toc_state。
// 只在切书/退出调用（脏写节流），不在每次点击时落盘；键数/书数有界。
void flush_toc_state() {
    const std::string& path = g_host.tocStateBookPath;
    if (path.empty() || !g_host.toc) return;
    std::vector<std::string> expanded = toc_model::expanded_keys(g_host.toc->GetModel());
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
// 目录右列文本：页族书（PDF/CBZ/DjVu，spine 单位就是页）显示页码；
// reflowable 书（EPUB/MOBI/TXT 等）没有印刷页码，显示该条目起点的全书百分比，
// 高度表未就绪时留空（不退化显示 0%）。
void refresh_toc_page_column() {
    if (!g_host.toc) return;
    g_host.toc->RowPageText = [](int spine) -> std::string {
        if (spine < 0 || !g_host.active) return std::string();
        const auto& book = g_host.active->book;
        if (book && book->is_paged()) return std::to_string(spine + 1);
        const scrollmetrics::BookMetrics& metrics = g_host.active->bookMetrics;
        if (metrics.count() <= 0) return std::string();
        const double total = metrics.total();
        if (!(total > 0.0)) return std::string();
        const double ratio = metrics.prefix(spine) / total;
        if (!(ratio >= 0.0 && ratio <= 1.0)) return std::string();
        return std::to_string(static_cast<int>(ratio * 100.0 + 0.5)) + "%";
    };
}

void apply_toc_visibility() {
    const bool inBook = g_host.active->book != nullptr;
    refresh_toc_page_column();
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

// 锚点 Y 必须取渲染树绝对盒（absolute_ri_box）：element::get_placement() 是相对
// 父级的局部盒，嵌套小节锚点会被判成“接近章首”，目录高亮因此长期错位。
void collect_anchor_ys(const std::shared_ptr<litehtml::render_item>& ri,
                       std::unordered_map<std::string, float>& out) {
    if (!ri) return;
    const litehtml::element::ptr el = ri->src_el();
    if (el) {
        const float y = static_cast<float>(absolute_ri_box(ri).y);
        const char* id = el->get_attr("id");
        if (id && *id) out.emplace(id, y);
        const char* nm = el->get_attr("name");
        if (nm && *nm) out.emplace(nm, y);
    }
    for (const auto& ch : ri->children()) collect_anchor_ys(ch, out);
}

// 锚点表按（文档指针, 文档高）缓存：sync_nav 每滚动帧都会调用，原实现每帧全 DOM
// 遍历一次，既贵又与排版不同步。文档或高度变化即重建。
struct AnchorCache {
    litehtml::document* doc = nullptr;
    float doc_h = -1.0f;
    std::unordered_map<std::string, float> ys;
};
AnchorCache g_anchorCache;

const std::unordered_map<std::string, float>& anchor_ys_for_current_doc() {
    litehtml::document* doc = g_host.active->doc.get();
    if (g_anchorCache.doc != doc || g_anchorCache.doc_h != g_host.active->doc_h) {
        g_anchorCache.ys.clear();
        g_anchorCache.doc = doc;
        g_anchorCache.doc_h = g_host.active->doc_h;
        if (doc) collect_anchor_ys(doc->root_render(), g_anchorCache.ys);
    }
    return g_anchorCache.ys;
}
}

int toc_item_for_viewport() {
    if (!g_host.toc || !g_host.active->doc) return -1;
    const int sid = g_host.active->cur_spine;
    if (sid < 0) return -1;

    const std::unordered_map<std::string, float>& anchorY = anchor_ys_for_current_doc();

    const float y = g_host.active->scroll_y;
    const toc_model::Model& m = g_host.toc->GetModel();
    int best = -1, first = -1;
    float bestY = -1.0f, firstY = 0.0f;
    for (size_t i = 0; i < m.nodes.size(); ++i) {
        const toc_model::Node& n = m.nodes[i];
        if (n.note || n.spine != sid) continue;
        const std::string frag = fragment_of_href(n.href);
        const auto it = frag.empty() ? anchorY.end() : anchorY.find(frag);
        if (it == anchorY.end()) continue;
        if (first < 0 || it->second < firstY) { first = static_cast<int>(i); firstY = it->second; }
        // +2px 容差：滚动落在标题底边时仍归入该小节。
        if (it->second <= y + 2.0f && it->second >= bestY) {
            best = static_cast<int>(i);
            bestY = it->second;
        }
    }
    if (best >= 0) return best;
    if (first >= 0) return first;   // 视口在首个锚点上方
    return toc_model::first_for_spine(m, sid);
}

std::string toc_chapter_label_for_viewport() {
    if (!g_host.toc) return {};
    const int it = toc_item_for_viewport();
    if (it < 0) return {};
    const toc_model::Model& m = g_host.toc->GetModel();
    const int top = toc_model::top_ancestor(m, it);
    if (top < 0) return {};
    return m.nodes[static_cast<size_t>(top)].label;
}

} // namespace ui_portable
