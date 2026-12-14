// C1：从 HostContract.cpp 拆出的标签控制器（逻辑等价，lambda→自由函数）。
#include "HostInternal.h"
#include "Commands.h"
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

// 标签条投影：标题/激活/显隐全部从 tabStates 单一真源派生。
// 显隐口径 = 多标签才显示（与旧 wxNotebook 页签一致，单标签阅读时零占用）。
void tabs_sync_strip() {
    if (!g_host.tabStrip) return;
    std::vector<wxString> titles;
    titles.reserve(g_host.tabStates.size());
    for (const auto& ts : g_host.tabStates)
        titles.push_back(wxString::FromUTF8(ts->title));
    g_host.tabStrip->SetTabs(std::move(titles), tab_index_of(g_host.active));
    const bool show = g_host.tabStates.size() > 1;
    if (g_host.tabStrip->IsShown() != show) {
        g_host.tabStrip->Show(show);
        if (auto* par = g_host.tabStrip->GetParent()) par->Layout();
    }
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

// C：登记某标签为本轮最近激活。defaultTab（无标签壳/首页）不在保活池，忽略。
void tab_mark_activated(TabState* ts) {
    if (!ts) return;
    if (tab_index_of(ts) < 0) return;
    ts->lastActiveSeq = ++g_host.tabActiveSeq;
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
    tab_mark_activated(ts);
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
    tabs_sync_strip();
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
    tabs_sync_strip();
    return idx;
}

// S-2：多标签页总开关运行时切换。
//   开→关：保留当前标签、关闭其余标签并隐藏标签栏（回到单阅读视图，当前书不重载）。
//   关→开：单标签视图下当前书已在标签 0；首页（无标签）时补登记首个标签，
//           之后开书各自成标签。
void tabs_set_mode_impl(bool enabled)
{
    if (g_cfg.enable_tabs == enabled) return;
    g_cfg.enable_tabs = enabled;
    const int keep = tab_index_of(g_host.active);
    if (!enabled) {
        // 从后往前关，避免下标位移；关闭非活跃标签不触发视图切换。
        for (int i = static_cast<int>(g_host.tabStates.size()) - 1; i >= 0; --i) {
            if (i == keep) continue;
            tabs_close_impl(i);
        }
        // 只剩一个标签（或没有）：标签条随真源收敛隐藏。
        tabs_sync_strip();
        return;
    }
    // 关→开：当前书若尚无标签则登记为标签 0（首页场景）。
    if (g_host.tabStates.empty()) {
        const std::string path = g_host.active ? g_host.active->path : std::string();
        if (!path.empty()) {
            const int idx = tab_state_add(path);
            tab_add_page(*g_host.tabStates[static_cast<size_t>(idx)]);
        }
    }
    tabs_sync_strip();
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
            tabs_sync_strip();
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
            // 按书偏好/书类型已切到本标签：菜单勾选与置灰态立即跟随，不等下一次命令。
            cmds::sync_menu_state();
            return true;
        }
        // 未加载标签才走 open_book（异步；loaded 由 apply_open_book 置位）。
        const bool ok = open_book(ts->path);
        cmds::sync_menu_state();
        return ok;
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
    tabs_sync_strip();
    // 关闭后 active 可能已换书或回首页（show_homepage 分支），菜单同步一次兜底。
    cmds::sync_menu_state();
}

int tabs_find_path_impl(const std::string& p) {
    const std::string key = book_identity_key(p);
    for (size_t i = 0; i < g_host.tabStates.size(); ++i)
        if (g_host.tabStates[i]->identityKey == key) return static_cast<int>(i);
    return -1;
}

// C：释放某标签的全量阅读资源，仅保留身份/位置/偏好快照（切回走冷启动重载）。
// 只对非活跃标签调用（活跃标签的文档由渲染链持有，不可在此释放）。顺序与
// TabState 析构保持一致：文档 → 书 → 容器 → 目标 → 度量，避免容器析构时
// 引用已销毁的渲染对象。
static void tab_state_release_full(TabState& ts) {
    // 1) JS 引擎注册表按文档指针键控：先 drop 再 reset（与 tabs_close 同口径）。
    if (ts.doc) srjs2::drop(ts.doc.get());
    if (ts.contNextDoc) srjs2::drop(ts.contNextDoc.get());
    if (ts.contPrevDoc) srjs2::drop(ts.contPrevDoc.get());
    if (ts.fxlDocOther) srjs2::drop(ts.fxlDocOther.get());
    ts.doc.reset();
    ts.contNextDoc.reset();
    ts.contNextSpine = -1;
    ts.contNextLayoutW = 0;
    ts.contNextHeight = 0.0f;
    ts.contNextBook = nullptr;
    ts.contPrevDoc.reset();
    ts.contPrevSpine = -1;
    ts.contPrevLayoutW = 0;
    ts.contPrevHeight = 0.0f;
    ts.contPrevBook = nullptr;
    ts.fxlDocOther.reset();
    ts.fxlDocOtherSpine = -1;
    ts.fxlDocOtherLayoutW = 0;
    ts.fxlDocOtherBook = nullptr;
    // 2) 书/渲染对象（container 持 target/metrics 裸指针，先销毁 container）。
    ts.book.reset();
    ts.container.reset();
    ts.target.reset();
    ts.metrics.reset();
    ts.loaded = false;
    // 位置快照（cur_spine/scroll_y）与 viewPrefs 有意保留；标记已有内存快照，
    // 切回冷启动时优先用它恢复（比 recorder 异步落库新）。
    ts.posKnown = true;
    // 3) 章节/预排版/度量缓存身份键与内容（防切回冷启动串用旧书数据）。
    ts.cacheBook = nullptr;
    ts.cacheSpine = -1;
    ts.cacheHtml.clear();
    ts.cacheFontSize = -1;
    ts.cacheLineHeight = -1.0f;
    ts.cacheDocWidth = -1;
    ts.cacheLayoutW = -1;
    ts.cacheWidthMode = -1;
    ts.cacheFontFamily.clear();
    ts.cacheFamilyOverride = false;
    ts.cacheParaSpacing = -1;
    ts.cacheIndentEm = -1.0f;
    ts.cacheJustify = false;
    ts.cacheSizeOverride = false;
    ts.preBook = nullptr;
    ts.preSpine = -1;
    ts.preFp = 0;
    ts.preEnableJS = false;
    ts.preCont = false;
    ts.preRaw.clear();
    ts.preHtml.clear();
    ts.prePlain.clear();
    ts.bookMetricsReady = false;
    ts.bookMetricsBook = nullptr;
    ts.bookMetricChars.clear();
    ts.bookMetricsFontSize = -1;
    ts.bookMetricsLineHeight = -1.0f;
    ts.bookMetricsLayoutW = -1;
    ts.bookMetricsFontFamily.clear();
    ts.bookMetricsBodyFont = false;
    ts.bookMetricsBodyFamily = false;
    ts.bookMetricsEnableJS = false;
    ts.bookMetricsCont = false;
    ts.bookMetricsLoadedFile.clear();
    // 4) 文档派生缓存：查找/选区/基帧/hover/zone/图片，全部指向已释放文档。
    ts.hitOffsets.clear();
    ts.chapterPlain.clear();
    ts.findSel = -1;
    ts.selection.clear();
    ts.textSel.clear();
    ts.textIndex.clear();
    ts.selArmed = false;
    ts.selDragging = false;
    ts.pendingFragment.clear();
    ts.copiedText.clear();
    ts.pendingHit = false;
    ts.pendingHitOffset = 0;
    ts.baseFrame = wxImage();
    ts.displayFrame = wxImage();
    ts.baseFrameW = 0;
    ts.baseFrameH = 0;
    ts.baseFrameValid = false;
    ts.baseFrameDoc = nullptr;
    ts.baseFrameSpine = -1;
    ts.baseFrameZoom = 0.0f;
    ts.baseFrameScrollY = 0.0f;
    ts.baseFrameOffsetX = 0.0f;
    ts.baseFrameOffsetY = 0.0f;
    ts.baseFrameThemeKey = 0;
    ts.baseFrameLogW = 0;
    ts.baseFrameLogH = 0;
    ts.baseFrameScale = 0.0f;
    ts.baseFrameStreamEpoch = -1;
    ts.stripShiftCarry = 0.0f;
    ts.lastSelRefreshRect = wxRect();
    ts.selHitRects.clear();
    ts.selHitValid = false;
    ts.selHitTextValid = false;
    ts.selHitTextBegin = 0;
    ts.selHitTextEnd = 0;
    ts.selHitDoc = nullptr;
    ts.selHitPrevDoc = nullptr;
    ts.selHitNextDoc = nullptr;
    ts.hoverOverCache.reset();
    ts.hoverTargetFromOver.reset();
    ts.hoverRiTarget.reset();
    ts.hoverRiDoc = nullptr;
    ts.zoneBook = nullptr;
    ts.zonePage = -1;
    ts.zoneLines.clear();
    ts.imageKeys.clear();
    ts.imageIndex = -1;
    ts.pendingAnchor = false;
    ts.pendingRatio = -1.0f;
    ts.pendingSnippet.clear();
    ts.pendingFingerprint.clear();
    ts.pendingLastOffset = 0;
    ts.verticalFont = 0;
    ts.verticalFontSize = -1;
    ts.verticalFontFamily.clear();
    ts.spreadIndex = 0;
    ts.verticalScrollX = 0.0f;
    ts.verticalContentW = 0.0f;
    for (int i = 0; i < 2; ++i) {
        ts.spreadCachePage[i] = -1;
        ts.spreadCacheW[i] = 0;
        ts.spreadCacheH[i] = 0;
        ts.spreadCacheRgba[i].clear();
    }
    ts.autoScroll.reset();
    ts.lastError.clear();
    ts.lastErrorKind = 0;
}

// C：保活标签数超限时驱逐最久未激活的后台标签。只释放资源、不删标签，
// 因此下标稳定；切回该标签时退化为冷启动 open_book（快照恢复位置/偏好）。
void tabs_evict_lru_if_needed() {
    std::vector<uitabs::EvictEntry> entries;
    entries.reserve(g_host.tabStates.size());
    for (const auto& ts : g_host.tabStates)
        entries.push_back({ts->loaded, ts->lastActiveSeq});
    const int active = tab_index_of(g_host.active);
    const int victim =
        uitabs::pick_eviction_index(entries, active, uitabs::kMaxLiveTabs);
    if (victim < 0) return;
    TabState* ts = tab_state_at(victim);
    if (!ts) return;
    // 后台标签切离时可能未触发 snapshot_save_active：先把 dirty 偏好落盘，
    // 否则冷启动重读磁盘会丢最近一次偏好修改。
    const BookSessionState sess = book_session_capture(*ts);
    if (sess.viewPrefsLoaded && sess.viewPrefs.dirty)
        sess.viewPrefs.save(sess.identityKey);
    const std::string path = ts->path;
    tab_state_release_full(*ts);
    pl_pool_erase(victim);   // 该标签预排版池一并销毁，切回时按需重建
    obs::log(1, std::string("tabs evict lru idx=") + std::to_string(victim) +
                    " path=" + path);
}

} // namespace ui_portable
