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

// ---- 目录布局三态：并排 / 整宽覆盖 / 收起 ----
// 窄窗下目录不能和正文并排：目录固定占 220 DIP，画布只剩「内容区宽 − 220」，
// 而版心是固定宽（width_mode=1 时恒为 document_width），放不下的那段落在客户区外
// 被裁掉——用户看到的是「正文右侧被切」。窄窗改「整宽覆盖」：目录改挂到
// canvasWrap 上绝对定位铺满内容区，画布保持整宽（因此目录收起时正文宽度不变，
// 滚动位置不动）。
namespace {

constexpr int kTocSplitMinWidth = 680;   // DIP：内容区 ≥ 此值并排，小于则整宽覆盖
constexpr int kTocPaneWidth = 220;

enum class TocMode { Hidden, Split, Overlay };

// 兼容层（SdlCompat）没有实现 wxWindow::Reparent，但 parent_ / children_ 与
// add_child / remove_child 都是公开的，且坐标、顶层指针、绘制顺序都在使用时沿
// parent_ 链现算（window_abs_logical / top_of / paint 逐子窗递归），所以直接改
// 父子关系就是 wx Reparent 的等价物；追加到新父的 children_ 末尾 = 画在
// canvas 与滚动条之上。add_child 会一并把事件传播的 m_parent 指向新父。
bool toc_reparent(wxWindow* win, wxWindow* newParent) {
    if (!win || !newParent || win == newParent) return false;
    if (win->GetParent() == newParent) return true;
    if (wxWindow* oldParent = win->GetParent()) oldParent->remove_child(win);
    win->parent_ = newParent;
    newParent->add_child(win);
    return true;
}

TocMode g_tocMode = TocMode::Hidden;
bool g_tocLayoutBusy = false;    // Unsplit/Split/SetSize 会再发 SIZE，防自激重入
bool g_tocSizeHookBound = false;

// 阈值取**内容区宽**（splitter 客户区宽，与覆盖/并排态无关），不取画布宽：
// 用画布宽会在并排态把 220 自理掉，跨阈值来回切态时自激抖动。
int toc_content_width() {
    if (!g_host.splitter) return 0;
    return g_host.splitter->GetClientSize().GetWidth();
}

// 覆盖态：目录必须是 canvasWrap 的绝对定位子窗，盖住 canvas 与纵向滚动条。
void toc_enter_overlay() {
    // ① 先退分栏：分栏还握着 win1_ 指针时会把目录按分栏几何 SetSize，必须先摘。
    if (g_host.splitter->IsSplit() && g_host.toc->GetParent() == g_host.splitter)
        g_host.splitter->Unsplit(g_host.toc);
    // ② 分栏记账也要改：Unsplit 后 win1_ 仍指着目录，splitter->Layout() 会继续按
    //    「只有一个子窗」的分支给**目录**铺满、把 canvasWrap 留在旧宽（实测 679→900
    //    时画布停在 663、目录被拉成 900）。改登记成 canvasWrap 独占整幅。
    g_host.splitter->Initialize(g_host.canvasWrap);
    // ③ 再改父级；④ 铺满内容区并抬到最上层（Raise = 移到 children_ 末尾）。
    toc_reparent(g_host.toc, g_host.canvasWrap);
    g_host.toc->SetPosition(wxPoint(0, 0));
    g_host.toc->SetSize(g_host.canvasWrap->GetClientRect());
    g_host.toc->Show();
    g_host.toc->Raise();
    g_tocMode = TocMode::Overlay;
}

// 并排态：先改挂回 splitter 再分栏，顺序反了 SplitVertically 会把目录留在原父窗。
void toc_enter_split() {
    toc_reparent(g_host.toc, g_host.splitter);
    if (!g_host.splitter->IsSplit())
        g_host.splitter->SplitVertically(g_host.toc, g_host.canvasWrap, kTocPaneWidth);
    g_host.toc->Show();
    g_tocMode = TocMode::Split;
}

void toc_enter_hidden() {
    if (g_host.splitter->IsSplit() && g_host.toc->GetParent() == g_host.splitter) {
        g_host.splitter->Unsplit(g_host.toc);   // Unsplit 连带把窗隐藏
    } else if (!g_host.splitter->IsSplit() &&
               g_host.toc->GetParent() == static_cast<wxWindow*>(g_host.splitter)) {
        // 建界面期从未分栏：分栏没登记过任何一子窗，Layout 只排 win1_/win2_，画布不会
        // 自己铺满。让画布独占整幅，目录退回「未登记的子窗 + 隐藏」（SIMP-51）。
        g_host.splitter->Initialize(g_host.canvasWrap);
    }
    // 覆盖态不搬回去，收起只是隐藏；未分栏/失步时同样要把这条子窗压掉，
    // 否则它按陈旧矩形继续参与绘制（子窗绘制沿 parent_ 链递归）。
    g_host.toc->Hide();
    g_tocMode = TocMode::Hidden;
}

// 窗口改宽：覆盖层跟随内容区、跨阈值自动切态。只绑一次（重复绑会重复消费同一条 SIZE）。
void ensure_toc_size_hook() {
    if (g_tocSizeHookBound || !g_host.canvasWrap) return;
    g_tocSizeHookBound = true;
    g_host.canvasWrap->Bind(wxEVT_SIZE, [](wxSizeEvent& e) {
        e.Skip();   // canvasWrap 上还有它的重排/浮层定位处理器，不能吃这条事件
        if (g_tocLayoutBusy) return;
        apply_toc_layout(g_tocMode != TocMode::Hidden);
    });
}

} // namespace

// 覆盖态：目录尺寸跟随内容区。幂等（尺寸没变不调 wx），因为 render_current_chapter
// 每帧都会经 apply_toc_visibility 走到这里。
void toc_sync_overlay_geometry() {
    if (g_tocMode != TocMode::Overlay || !g_host.toc || !g_host.canvasWrap) return;
    const wxRect want = g_host.canvasWrap->GetClientRect();
    if (g_host.toc->GetPosition() == want.GetTopLeft() &&
        g_host.toc->GetSize() == want.GetSize())
        return;
    g_host.toc->SetPosition(want.GetTopLeft());
    g_host.toc->SetSize(want);
}

void apply_toc_layout(bool show) {
    if (!g_host.splitter || !g_host.toc || !g_host.canvasWrap) return;
    ensure_toc_size_hook();
    const int width = toc_content_width();
    TocMode want;
    if (!show) want = TocMode::Hidden;
    else if (width <= 0) return;   // 建界面期还没有真实宽度：等第一条 SIZE 再定
    else want = width < kTocSplitMinWidth ? TocMode::Overlay : TocMode::Split;

    g_tocLayoutBusy = true;
    if (want != g_tocMode) {
        if (want == TocMode::Overlay) toc_enter_overlay();
        else if (want == TocMode::Split) toc_enter_split();
        else toc_enter_hidden();
        // 切态后立刻把两窗几何落地：本次 SIZE 可能就来自「分栏替目录铺满」那一步，
        // 不主动排一次，画布会停在上一态的宽（SIZE 不会再自己来一遍）。
        if (g_host.splitter) g_host.splitter->Layout();
    } else if (want == TocMode::Hidden &&
               (g_host.toc->IsShown() || g_host.splitter->IsSplit())) {
        // 模式与真实窗口失步：有入口绕过三态机直接把目录分栏/显示过（SIMP-51 的
        // 「首页仍有一条 220 DIP 空目录栏」就是历史 create_host 直调 SplitVertically
        // 留下的——模式变量停在默认 Hidden，这里便以为「已经收起」而跳过）。
        // 模式自报「已收起」不算数，按真实状态纠偏一次（幂等）。
        toc_enter_hidden();
        if (g_host.splitter) g_host.splitter->Layout();
    }
    g_tocLayoutBusy = false;
    toc_sync_overlay_geometry();
}

void toggle_toc(bool show) { apply_toc_layout(show); }

// ---- moved from wx_portable_host.cpp line 4608 ----
void apply_toc_visibility() {
    const bool inBook = g_host.active->book != nullptr;
    apply_toc_layout(inBook && g_cfg.displayTOC);
    if (g_host.vscroll) {
        const bool was = g_host.vscroll->IsShown();
        const bool want = inBook && g_cfg.displayScrollBar;
        g_host.vscroll->Show(want);
        // 首启滚动条宽 0：sizer 对**隐藏项**给 0，而 Show(true) 只改 hidden，不触发重排，
        // 于是「开书这一刻才显示出来」的滚动条永远停在 0 宽（只有用户自己 resize 一次才好）。
        // 显隐状态真变了就把这一层重排一次。SR_NO_SBAR_RELAYOUT 是反证臂开关。
        if (was != want && want && !std::getenv("SR_NO_SBAR_RELAYOUT"))
            if (auto* par = g_host.vscroll->GetParent()) par->Layout();
    }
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
        const char* aid = el->get_attr("aid");
        if (aid && *aid) {
            out.emplace(aid, y);
            out.emplace(std::string("aid-") + aid, y);
        }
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

    const toc_model::Model& m = g_host.toc->GetModel();
    // 在途锚点跳转（跨章目录项/内链）：目标节点由 pendingFragment 明确指定，
    // 此时锚点表可能还是上一份文档的——先按 fragment 命中，别把当前项闪回章首
    //（父项）再等排版完成后才改回所点的子项。
    if (!g_host.active->pendingFragment.empty()) {
        for (size_t i = 0; i < m.nodes.size(); ++i) {
            const toc_model::Node& n = m.nodes[i];
            if (n.note || n.spine != sid) continue;
            if (fragment_of_href(n.href) == g_host.active->pendingFragment) return static_cast<int>(i);
        }
    }

    const std::unordered_map<std::string, float>& anchorY = anchor_ys_for_current_doc();

    const float y = g_host.active->scroll_y;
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
