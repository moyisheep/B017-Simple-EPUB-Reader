// 巨型 litehtml DOM 的后台析构：数十万 render_item/line_box/shared_ptr 在 UI 线程释放
// 会造成 100ms+ 卡顿。调用方把待释放对象 move 进来（容器随对象一并移交时，其成员声明
// 顺序须保证 doc 先于 container 析构），后台线程批量在锁外释放；退出时 join 防悬垂。
#pragma once

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace litehtml { class document; }

namespace ui_portable {

class PortableContainer;

struct DeferredDoc {
    std::shared_ptr<PortableContainer> container;
    std::shared_ptr<litehtml::document> doc;
};

class DocGraveyard {
public:
    static DocGraveyard& instance()
    {
        static DocGraveyard inst;
        return inst;
    }

    template <typename T>
    void push(T&& item)
    {
        std::shared_ptr<void> holder = std::make_shared<T>(std::forward<T>(item));
        bool dropping = false;
        {
            std::lock_guard<std::mutex> lk(m_mu);
            if (m_stopping.load(std::memory_order_acquire)) dropping = true;
            else m_items.push_back(std::move(holder));
        }
        if (dropping) { sink_add(std::move(holder)); return; }
        m_cv.notify_one();
    }

    // 退出拆宿主前调用：立即停掉后台析构线程并丢弃未完成的析构批次（移交 OS 回收），
    // 避免退出时在 atexit/关窗链里串行析构数百个巨型 DOM 并与主线程争抢堆锁/字体锁。
    void shutdown()
    {
        {
            std::lock_guard<std::mutex> lk(m_mu);
            if (!m_stopping.exchange(true)) drain_items_to_sink_locked();
        }
        m_cv.notify_all();
        if (m_thread.joinable()) m_thread.join();
    }

private:
    DocGraveyard()
    {
        m_thread = std::thread([this] {
            for (;;) {
                std::vector<std::shared_ptr<void>> batch;
                {
                    std::unique_lock<std::mutex> lk(m_mu);
                    m_cv.wait(lk, [this] { return m_stopping.load() || !m_items.empty(); });
                    if (m_stopping.load()) return;
                    batch.swap(m_items);
                }
                for (auto& item : batch) {
                    if (m_stopping.load(std::memory_order_acquire)) {
                        std::lock_guard<std::mutex> slk(m_sinkMu);
                        for (auto& rest : batch) {
                            if (rest) exit_sink().push_back(std::move(rest));
                        }
                        break;
                    }
                    item.reset();
                }
            }
        });
    }

    ~DocGraveyard() { shutdown(); }

    void drain_items_to_sink_locked()
    {
        if (m_items.empty()) return;
        std::lock_guard<std::mutex> slk(m_sinkMu);
        for (auto& it : m_items) {
            if (it) exit_sink().push_back(std::move(it));
        }
        m_items.clear();
    }

    void sink_add(std::shared_ptr<void> p)
    {
        std::lock_guard<std::mutex> slk(m_sinkMu);
        exit_sink().push_back(std::move(p));
    }

    static std::vector<std::shared_ptr<void>>& exit_sink()
    {
        // 有意不析构：退出阶段跳过已废弃文档的析构，内存/句柄由 OS 进程退出时统一回收。
        static auto* s_sink = new std::vector<std::shared_ptr<void>>();
        return *s_sink;
    }

    DocGraveyard(const DocGraveyard&) = delete;
    DocGraveyard& operator=(const DocGraveyard&) = delete;

    std::mutex m_mu;
    std::mutex m_sinkMu;
    std::condition_variable m_cv;
    std::vector<std::shared_ptr<void>> m_items;
    std::thread m_thread;
    std::atomic<bool> m_stopping{ false };
};

} // namespace ui_portable

namespace ui_portable {
inline void defer_doc(std::shared_ptr<PortableContainer> ctr, std::shared_ptr<litehtml::document> doc)
{
    if (doc) DocGraveyard::instance().push(DeferredDoc{ std::move(ctr), std::move(doc) });
}
}
