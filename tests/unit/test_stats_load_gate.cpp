// StatsLoadGate 回归：统计异步装载的代次作废（SIMP-18 S1）。
//
// 关键行为：快速连开三本书时，只有最后一次请求的结果能落地；先到的旧结果必须
// 被拒绝。统计页把它用在「全量数据」与「章节列表」两条异步链上。

#include "../App/StatsLoadGate.h"

#include <chrono>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

static int g_fail = 0;
#define CHECK(cond) do { if (!(cond)) { \
    std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_fail; \
} } while (0)

int main() {
    using stats_win::LoadGate;

    // 1) 顺序语义：三次请求只有最后一次被接受。
    {
        LoadGate gate;
        const int first = gate.next();
        const int second = gate.next();
        const int third = gate.next();
        CHECK(!gate.accept(first));
        CHECK(!gate.accept(second));
        CHECK(gate.accept(third));
        CHECK(gate.current() == third);
    }

    // 2) 乱序完成：三个线程各自完成，最后落地的是最新代次。
    {
        LoadGate gate;
        const int gen1 = gate.next();
        const int gen2 = gate.next();
        const int gen3 = gate.next();
        std::vector<int> landed;
        std::mutex mtx;
        auto finish = [&](int gen) {
            std::this_thread::sleep_for(std::chrono::milliseconds(gen * 3));
            if (gate.accept(gen)) {
                std::lock_guard<std::mutex> lk(mtx);
                landed.push_back(gen);
            }
        };
        std::thread t1(finish, gen1);
        std::thread t2(finish, gen2);
        std::thread t3(finish, gen3);
        t1.join();
        t2.join();
        t3.join();
        CHECK(landed.size() == 1);
        CHECK(!landed.empty() && landed[0] == gen3);
    }

    // 3) 同步装载开关：invalidate 之后在途结果全部作废。
    {
        LoadGate gate;
        const int inFlight = gate.next();
        gate.invalidate();
        CHECK(!gate.accept(inFlight));
        CHECK(gate.accept(gate.next()));
    }

    if (g_fail) {
        std::printf("stats_load_gate: %d FAIL\n", g_fail);
        return 1;
    }
    std::printf("stats_load_gate: ALL PASS\n");
    return 0;
}
