#include "TabManager.h"

#include "BookFactory.h"
#include "SimpleContainer.h"
#include "TocPanel.h"
#include "ReadingRecorder.h"
#include "AppStates.h"
  #include "ToolsWin.h"      // E2：SetStatus/a2w 平台件（原 Tools.h）
#include "Lang.h"

#include <chrono>
#include <algorithm>
#include <cstdio>

// 全局定义（所有权归 TabManager；g_vd 为激活实例的非拥有别名）
std::unique_ptr<TabManager> g_tabs;
int g_active = -1;

TabManager& TabManager::inst()
{
    if (!g_tabs) g_tabs = std::make_unique<TabManager>();
    return *g_tabs;
}

TabDoc* TabManager::active() const
{
    return at(m_active);
}

int TabManager::findByPath(const std::wstring& path) const
{
    for (size_t i = 0; i < m_tabs.size(); ++i)
        if (m_tabs[i]->path == path) return static_cast<int>(i);
    return -1;
}

int TabManager::findByGen(std::uint64_t gen) const
{
    if (!gen) return -1;
    for (size_t i = 0; i < m_tabs.size(); ++i)
        if (m_tabs[i]->loadGen == gen) return static_cast<int>(i);
    return -1;
}

int TabManager::add(const std::wstring& path)
{
    if (static_cast<int>(m_tabs.size()) >= kMaxTabs) return -1;
    auto book = BookFactory::create(path);
    if (!book) return -1;

    auto doc = std::make_unique<TabDoc>();
    doc->path = path;
    doc->book = std::move(book);
    doc->ownerTag = static_cast<int>(m_tabs.size()) + 1;   // 0 保留给“未标记”
    doc->vd = std::make_unique<VirtualDoc>();
    doc->vd->m_ownerTag = doc->ownerTag;
    const int idx = static_cast<int>(m_tabs.size());
    m_tabs.push_back(std::move(doc));
    return idx;
}

void TabManager::erase(int idx)
{
    TabDoc* victim = at(idx);
    if (!victim) return;
    // 切走正在关闭的实例：先把偏移落回其快照（供上层持久化参考）
    if (m_active == idx && g_vd)
        victim->savedOffset.store(g_offsetY.load(std::memory_order_relaxed));

    // 若被关闭者正是激活实例，先解除全局别名，避免析构后悬挂
    if (m_active == idx)
    {
        g_book.reset();
        g_vd = nullptr;
        m_active = -1;
        g_active = -1;
    }

    m_tabs.erase(m_tabs.begin() + idx);

    // 索引前移：修正激活下标 + 每个实例的 ownerTag（消息标记随索引走）
    if (m_active > idx) --m_active;
    g_active = m_active;
    for (size_t i = 0; i < m_tabs.size(); ++i)
        m_tabs[i]->ownerTag = static_cast<int>(i) + 1,
        m_tabs[i]->vd->m_ownerTag = m_tabs[i]->ownerTag;
}

void TabManager::clear()
{
    m_tabs.clear();
    m_active = -1;
    g_active = -1;
    g_book.reset();
    g_vd = nullptr;
}

void TabManager::saveActiveOffset()
{
    TabDoc* t = active();
    if (!t) return;
    t->savedOffset.store(g_offsetY.load(std::memory_order_relaxed));
    // 后台搜索随切换终止，避免其 WM_SEARCH_UPDATE 污染激活实例浮层
    if (t->vd) t->vd->cancel_search();
}

long long TabManager::bind(int idx)
{
    TabDoc* t = at(idx);
    if (!t) return 0;

    // 轻量绑定：仅重指激活指针与全局状态，不重建渲染文档集。
    m_active = idx;
    g_active = idx;
    g_book = t->book;                 // 非拥有语义：真实所有权在 TabManager
    g_vd = t->vd.get();
    g_states.isLoaded = t->loaded;
    g_offsetY.store(t->savedOffset.load(std::memory_order_relaxed),
        std::memory_order_relaxed);
    g_find_pending.clear();
    return 0;
}

long long TabManager::activate(int idx)
{
    const auto t0 = std::chrono::steady_clock::now();
    TabDoc* target = at(idx);
    if (!target || idx == m_active) { m_lastSwitchUs = 0; return 0; }

    saveActiveOffset();
    bind(idx);

    // ---- 渲染宿主重绑（snapshot_docs / adopt_docs 链路，无 Book::load）----
    if (g_cMain)
    {
        g_cMain->clear();
        g_cMain->set_book(g_book);
        std::vector<litehtml::document::ptr> docs;
        std::vector<float> heights;
        target->vd->snapshot_docs(docs, heights);
        g_cMain->adopt_docs(std::move(docs), std::move(heights));
    }

    // ---- UI 联动：目录 / 记录器（书签·统计）/ 查找浮层 ----
    if (g_toc && g_book) g_toc->Load(g_book->get_ocf_package());
    if (g_recorder)
    {
        // batch26/F-1：切换路径改为异步投递（纯内存快照），不再同步 SQLite 提交，
        // 避免偶发 >100ms 阻塞；旧书记录在 openBook 前已由 flushAsync 入队，
        // 由后台 OnFlush 定时器 / 退出 flush() / 析构 drain 统一落盘，数据不丢。
        g_recorder->flushAsync();
        g_recorder->openBook(g_book->get_book_path());
    }
    if (g_hView) PostMessage(g_hView, WM_SEARCH_UPDATE, 0, 0);
    if (g_hView) InvalidateRect(g_hView, nullptr, TRUE);
    if (g_hStatus)
    {
        const std::wstring label = target->book->get_title().empty()
            ? std::wstring() : a2w(target->book->get_title());
        (void)label;   // 标题由壳层标签条负责；状态栏仅报告切换耗时
    }

    const auto t1 = std::chrono::steady_clock::now();
    m_lastSwitchUs = std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count();

    // 计时证据：写盘供自动化读取（<100ms 断言）
    wchar_t dir[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"SR_SETTINGS_DIR", dir, MAX_PATH) != 0)
    {
        const std::wstring probe = std::wstring(dir) + L"\\sr_switch_timing.txt";
        FILE* f = nullptr;
        if (_wfopen_s(&f, probe.c_str(), L"w") == 0 && f)
        {
            std::fwprintf(f, L"%lld\n", m_lastSwitchUs);
            std::fclose(f);
        }
    }

    const std::wstring msg = lang::tr_or("tab.switch_done", L"标签切换：")
        + std::to_wstring(m_lastSwitchUs / 1000) + L" ms";
    SetStatus(STATUSBAR_INFO, msg.c_str());
    return m_lastSwitchUs;
}
