#pragma once
// S-1 阶段 2：多标签文档实例化（TabManager）。
//
// 架构：每个标签持有一套独立的 {Book 实例(shared_ptr), VirtualDoc 实例(unique_ptr,
// 自带 worker 线程)}；容器 g_cMain / 目录 g_toc / 记录器 g_recorder 仍为单份
// （渲染宿主单窗口，切换时重绑文档集）。全局 g_book / g_vd 是“激活指针”，
// 由 TabManager 在切换时 reassign 到激活实例的非拥有别名——所有权归 TabManager。
#include <memory>
#include <string>
#include <atomic>
#include <vector>
#include <cstdint>

#include "Constants.h"     // kMaxTabs / 全局 extern 声明
#include "VirtualDoc.h"    // VirtualDoc（每实例自带 worker）
#include "Book.h"          // Book / BookFactory 在 .cpp 内

struct TabDoc {
    std::wstring path;
    std::shared_ptr<Book> book;          // 拥有：本标签独立的 Book 实例
    std::unique_ptr<VirtualDoc> vd;      // 拥有：本标签独立的 VirtualDoc + 独立 worker
    int  ownerTag = -1;                  // 编入回调载荷 ownerTag（旧路径：WPARAM 高 16 位）
    bool loaded = false;                 // 异步 parse 是否完成
    std::uint64_t loadGen = 0;           // 关联 in-flight / 最近一次 parse 的生成号（B1：uint64 中立）
    std::atomic<float> savedOffset{ 0.0f }; // 切出时捕获的滚动偏移（位置独立）
};

class TabManager {
public:
    static TabManager& inst();

    int  count() const { return static_cast<int>(m_tabs.size()); }
    int  activeIndex() const { return m_active; }
    TabDoc* active() const;
    TabDoc* at(int i) const { return (i >= 0 && i < static_cast<int>(m_tabs.size())) ? m_tabs[i].get() : nullptr; }
    int  findByPath(const std::wstring& path) const;
    int  findByGen(std::uint64_t gen) const;

    // 新建实例（BookFactory::create + new VirtualDoc），返回索引；不支持格式返回 -1。
    // 不触发 parse；由调用方决定何时 load。
    int  add(const std::wstring& path);

    // 移除实例（析构 VirtualDoc 会 join 其 worker）；更新激活索引与全局指针。
    void erase(int idx);
    void clear();

    // 轻量绑定：仅重指激活指针（g_book/g_vd/g_states/g_offsetY），不重建渲染文档集。
    // 打开新标签解析流程使用；activate() 在其上追加渲染宿主重绑 + UI 联动。
    long long bind(int idx);

    // 瞬时激活：保存旧实例偏移 → 重绑全局激活指针 → 重绑渲染宿主文档集 / 目录 / 记录器。
    // 返回本次切换耗时（微秒）。
    long long activate(int idx);

    // 把当前 g_offsetY 写入激活标签的快照。
    void saveActiveOffset();

    long long lastSwitchUs() const { return m_lastSwitchUs; }

private:
    std::vector<std::unique_ptr<TabDoc>> m_tabs;
    int m_active = -1;
    long long m_lastSwitchUs = 0;
};

// 全局 TabManager 拥有所有 TabDoc 实例；g_active 为当前激活索引镜像。
extern std::unique_ptr<TabManager> g_tabs;
extern int g_active;
