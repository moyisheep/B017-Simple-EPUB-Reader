// C2：统一后台任务队列（优先级 + 取消令牌 + 确定性关停）。
// 开书/预排版/预取/统计/搜索共用；submit/stop 只在 UI 线程调用。
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace ui_portable {

enum class JobPriority {
    Interactive = 0,   // 预排版 Jump / Current
    Normal = 1,        // 预排版 Prefetch / 全书搜索
    Background = 2,    // 开书加载 / 预取解压 / 延迟字数
};

class JobToken {
public:
    void cancel() { cancelled_.store(true, std::memory_order_release); }
    bool cancelled() const { return cancelled_.load(std::memory_order_acquire); }

    // 等任务结束（含取消跳过）：仅供需要 join 语义的调用方（全书搜索）。
    void wait() {
        std::unique_lock<std::mutex> lk(mu_);
        cv_.wait(lk, [this] { return done_; });
    }
    void finish() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            done_ = true;
        }
        cv_.notify_all();
    }
    bool finished() const {
        std::lock_guard<std::mutex> lk(mu_);
        return done_;
    }

private:
    std::atomic<bool> cancelled_{ false };
    mutable std::mutex mu_;
    std::condition_variable cv_;
    bool done_ = false;
};

class JobQueue {
public:
    static JobQueue& get();

    // 返回令牌供调用方取消；任务的 CallAfter 回投仍由调用方负责代际校验。
    std::shared_ptr<JobToken> submit(JobPriority prio,
                                     std::function<void(const JobToken&)> fn);

    // 取消未开始任务并 join 全部 worker（在跑任务执行完才返回）。
    void stop();

    JobQueue(const JobQueue&) = delete;
    JobQueue& operator=(const JobQueue&) = delete;

private:
    JobQueue() = default;

    struct Item {
        JobPriority prio = JobPriority::Normal;
        uint64_t seq = 0;
        std::shared_ptr<JobToken> token;
        std::function<void(const JobToken&)> fn;
    };

    void ensure_started_locked();
    void loop();

    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<Item> q_;   // 按 (prio, seq) 升序
    std::vector<std::thread> workers_;
    std::vector<std::weak_ptr<JobToken>> tokens_;
    uint64_t seq_ = 0;
    bool stopping_ = false;
};

JobQueue& job_queue();
void job_queue_stop();

} // namespace ui_portable
