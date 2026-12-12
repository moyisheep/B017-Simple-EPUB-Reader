// G12：开书代际 last-wins 中性门回归（uigate::GenerationGate，std-only 头直编）。
// 覆盖：初始代际、next 单调递增、仅最新代际非过期、invalidate 作废在途令牌、
// 并发派发令牌互不相同且无丢失。
#define NOMINMAX
#include "../App/GenerationGate.h"

#include <cstdio>
#include <cstdint>
#include <set>
#include <thread>
#include <vector>

namespace {
int g_fail = 0;
int g_pass = 0;
void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); ++g_fail; }
    else ++g_pass;
}
}

int main()
{
    // ---- 1. 初始：代际 0，尚无在途令牌 ----
    {
        uigate::GenerationGate gate;
        check(gate.current() == 0, "fresh gate current == 0");
        check(!gate.is_stale(0), "token 0 matches fresh gate");
    }

    // ---- 2. 连续派发：令牌 1/2/3，last-wins 仅最新存活 ----
    {
        uigate::GenerationGate gate;
        const std::uint64_t g1 = gate.next();
        check(g1 == 1 && gate.current() == 1, "first token == 1");
        check(!gate.is_stale(g1), "token 1 alive before next request");

        const std::uint64_t g2 = gate.next();
        check(g2 == 2, "second token == 2");
        check(gate.is_stale(g1), "token 1 superseded by token 2");
        check(!gate.is_stale(g2), "token 2 alive");

        const std::uint64_t g3 = gate.next();
        check(g3 == 3, "third token == 3");
        check(gate.is_stale(g1) && gate.is_stale(g2), "older tokens stale");
        check(!gate.is_stale(g3), "newest token 3 alive");
    }

    // ---- 3. invalidate：宿主销毁作废全部在途令牌，之后仍可正常派发 ----
    {
        uigate::GenerationGate gate;
        const std::uint64_t g1 = gate.next();
        gate.invalidate();
        check(gate.is_stale(g1), "token stale after invalidate");
        const std::uint64_t g2 = gate.next();
        check(g2 == gate.current() && !gate.is_stale(g2), "post-invalidate next works");
    }

    // ---- 4. 并发派发：令牌无重复，总数无丢失 ----
    {
        uigate::GenerationGate gate;
        static constexpr int kThreads = 8;
        static constexpr int kPerThread = 250;
        std::vector<std::thread> pool;
        std::vector<std::vector<std::uint64_t>> tokens(kThreads);
        for (int t = 0; t < kThreads; ++t) {
            pool.emplace_back([&gate, &tokens, t]() {
                for (int i = 0; i < kPerThread; ++i)
                    tokens[t].push_back(gate.next());
            });
        }
        for (auto& th : pool) th.join();

        std::set<std::uint64_t> uniq;
        for (const auto& tv : tokens)
            for (std::uint64_t tok : tv) uniq.insert(tok);
        const int total = kThreads * kPerThread;
        check(static_cast<int>(uniq.size()) == total, "concurrent tokens all distinct");
        check(static_cast<int>(gate.current()) == total, "current == dispatched total");
    }

    if (g_fail) { std::printf("generation_gate: %d FAILED\n", g_fail); return 1; }
    std::printf("generation_gate: %d checks passed\n", g_pass);
    return 0;
}
