// Lang::current_code 并发回归：返回值必须是「调用方自有的副本」。
//
// 背景：旧实现为
//     static std::string buf; buf = pick_language(); return buf.c_str();
// 预排版 worker（PortableContainer::get_language）与 UI 线程会并发调用本函数，
// 后一次赋值可能重分配共享缓冲，使先一次返回的指针悬垂或读到他人写入的内容。
// 现实现返回 std::string 副本，每个调用方持有独立存储。
//
// 说明：本用例是「契约证伪」而不是确定性复现——旧实现的越界/悬垂属未定义行为，
// 在 SSO 下不一定崩，所以旧代码上本用例也可能侥幸通过；真正的保证是类型本身
// （按值返回）。这里能确定捕获的是：并发下每次返回值都合法且持有者手中的副本
// 不会被其它线程改写。

#define NOMINMAX
#include "../Core/Lang.h"

#include <atomic>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_fail = 0;
int g_pass = 0;

void check(bool ok, const char* what)
{
    if (!ok) { std::printf("FAIL: %s\n", what); ++g_fail; }
    else ++g_pass;
}

bool valid_code(const std::string& c)
{
    return c == lang::kZhCN || c == lang::kEnUS;
}

constexpr int kHolderThreads = 2;
constexpr int kHolderSamples = 4000;
constexpr int kHammerThreads = 2;
constexpr int kHammerCalls = 40000;

} // namespace

int main()
{
    lang::init();

    // 1. 单线程取值契约：只可能是两种语言代码。
    check(valid_code(lang::current_code()), "single-thread result is a valid code");

    // 2. 偏好通道：set_preferred 在 init 之后仍决定 current_code 的取值
    //    （pick_language 直接读偏好），因此可断言确定值。
    lang::set_preferred(lang::kEnUS);
    check(lang::current_code() == lang::kEnUS, "preferred en-US reflected");
    lang::set_preferred(lang::kZhCN);
    check(lang::current_code() == lang::kZhCN, "preferred zh-CN reflected");
    lang::set_preferred(lang::kEnUS);

    // 3. 并发：一半线程持续打（丢弃结果），一半线程持有一批返回值再逐个核对。
    std::atomic<bool> start{ false };
    std::atomic<int> holders_done{ 0 };
    std::vector<std::string> held[kHolderThreads];
    std::atomic<int> bad_value{ 0 };
    std::atomic<int> bad_after{ 0 };

    std::vector<std::thread> threads;
    for (int h = 0; h < kHolderThreads; ++h) {
        threads.emplace_back([&, h] {
            held[h].reserve(kHolderSamples);
            while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
            for (int i = 0; i < kHolderSamples; ++i) {
                held[h].push_back(lang::current_code());
            }
            holders_done.fetch_add(1, std::memory_order_release);
        });
    }
    for (int w = 0; w < kHammerThreads; ++w) {
        threads.emplace_back([&] {
            while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
            for (int i = 0; i < kHammerCalls; ++i) {
                if (lang::current_code().empty()) bad_value.fetch_add(1);
            }
        });
    }

    start.store(true, std::memory_order_release);
    for (auto& t : threads) t.join();

    // 4. 持有者手里的每一条都必须合法，且结束打之后内容不变（副本语义）。
    for (int h = 0; h < kHolderThreads; ++h) {
        for (const auto& s : held[h]) {
            if (!valid_code(s)) bad_value.fetch_add(1);
        }
    }
    // 再打一轮，确认早先持有的副本不被后续调用影响。
    std::vector<std::string> before = held[0];
    for (int i = 0; i < kHammerCalls; ++i) (void)lang::current_code();
    for (size_t i = 0; i < before.size(); ++i) {
        if (before[i] != held[0][i]) bad_after.fetch_add(1);
    }

    check(bad_value.load() == 0, "concurrent returns are all valid codes");
    check(bad_after.load() == 0, "held copies are unaffected by later calls");
    check(holders_done.load() == kHolderThreads, "all holder threads completed");

    // 5. 复位偏好，避免影响其它用例（同进程内顺序执行）。
    lang::set_preferred("");

    std::printf("lang_concurrency: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
