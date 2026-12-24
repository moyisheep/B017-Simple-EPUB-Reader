// StatsLoadGate.height — 统计异步装载的代次闸门（纯标准库，可无头单测）。
//
// 用法：请求方 gen = gate.next() 交给工作线程；回投时只有 gate.accept(gen)
// 为真才允许落地。作用：快速连开多本 / 连续刷新时，只有最后一次请求的结果
// 能覆盖界面，早到的旧结果被丢弃（否则会出现「前一本的数据盖掉后一本」）。
#pragma once

namespace stats_win {

class LoadGate {
public:
    int  next() { return ++m_generation; }
    bool accept(int gen) const { return gen == m_generation; }
    void invalidate() { ++m_generation; }
    int  current() const { return m_generation; }

private:
    int m_generation = 0;
};

} // namespace stats_win
