// C2：统一后台任务队列实现（2 worker：交互任务不被长加载饿死）。
#include "JobQueue.h"

#include <algorithm>

namespace ui_portable {

JobQueue& JobQueue::get() {
    // 进程级不析构：worker 线程与 PrelayoutService 等其它函数局部静态的析构顺序
    // 不可控，静态对象先析构会让 stop()/submit() 访问已销毁的 mutex；泄漏一份
    // 单例（退出时由系统回收）比退出期 UB 安全。
    static JobQueue* s = new JobQueue();
    return *s;
}

JobQueue& job_queue() { return JobQueue::get(); }

void JobQueue::ensure_started_locked() {
    if (!workers_.empty() || stopping_) return;
    workers_.reserve(2);
    for (int i = 0; i < 2; ++i)
        workers_.emplace_back([this] { loop(); });
}

std::shared_ptr<JobToken> JobQueue::submit(JobPriority prio,
                                           std::function<void(const JobToken&)> fn) {
    auto token = std::make_shared<JobToken>();
    std::lock_guard<std::mutex> lk(mu_);
    ensure_started_locked();
    Item item;
    item.prio = prio;
    item.seq = seq_++;
    item.token = token;
    item.fn = std::move(fn);
    auto pos = q_.end();
    while (pos != q_.begin()) {
        auto prev = pos - 1;
        // P1-a（审阅第 1 轮）：保持队列按 (prio, seq) 升序——
        // prev 应排在新任务之前 ⇔ prev 优先级更高（数值更小）或同优先级但更早入队。
        if (prev->prio < prio || (prev->prio == prio && prev->seq < item.seq)) break;
        --pos;
    }
    q_.insert(pos, std::move(item));
    if (tokens_.size() > 512) {
        tokens_.erase(std::remove_if(tokens_.begin(), tokens_.end(),
                                     [](const std::weak_ptr<JobToken>& w) {
                                         return w.expired();
                                     }),
                      tokens_.end());
    }
    tokens_.push_back(token);
    cv_.notify_one();
    return token;
}

void JobQueue::loop() {
    for (;;) {
        Item item;
        {
            std::unique_lock<std::mutex> lk(mu_);
            cv_.wait(lk, [this] { return stopping_ || !q_.empty(); });
            if (stopping_) return;
            item = std::move(q_.front());
            q_.pop_front();
        }
        if (item.token->cancelled()) {
            item.token->finish();
            continue;
        }
        try {
            item.fn(*item.token);
        } catch (...) {
            // 任务异常不拖垮队列；调用方自行保证失败路径回投。
        }
        item.token->finish();
    }
}

void JobQueue::stop() {
    std::vector<std::thread> workers;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (workers_.empty() && q_.empty() && tokens_.empty()) return;
        stopping_ = true;
        for (auto& w : tokens_) {
            if (auto t = w.lock()) t->cancel();
        }
        for (auto& item : q_) {
            item.token->cancel();
            item.token->finish();   // 未开始任务直接完成，wait() 调用方不被挂住
        }
        tokens_.clear();
        q_.clear();
        workers.swap(workers_);
    }
    cv_.notify_all();
    for (auto& w : workers)
        if (w.joinable()) w.join();
    std::lock_guard<std::mutex> lk(mu_);
    stopping_ = false;
    if (!q_.empty()) ensure_started_locked();   // stop 期间提交的任务不丢
}

void job_queue_stop() { JobQueue::get().stop(); }

} // namespace ui_portable
