#pragma once

#include <string>
#include <chrono>

#include <Windows.h>


// B1 性能：Timer/TimerOutput 已改为无开销空实现。
// 原实现每个文本运行构造 Timer（std::string 拷贝 + 单例 vector 累加），
// present 末尾逐条 OutputDebugStringA——一帧数百次堆分配，是帧耗时大头。
// 保留类接口使既有调用点零改动编译；如需重新计时再恢复原实现（见 git 历史）。
class Timer {
public:
    Timer(const std::string& name = "Timer") { (void)name; }
    ~Timer() = default;

    Timer(const Timer&) = delete;
    Timer& operator=(const Timer&) = delete;
    Timer(Timer&&) = default;
    Timer& operator=(Timer&&) = default;
};


class TimerOutput
{
public:
    static TimerOutput& Instance()
    {
        static TimerOutput instance;
        return instance;
    }
    void add(std::string name, uint64_t duration) { (void)name; (void)duration; }
    void print() {}

    void clear() {}
    void start(std::string info = "timer") { (void)info; }
    void end() {}
private:
    TimerOutput() = default;
    ~TimerOutput() = default;

    TimerOutput(const TimerOutput&) = delete;
    TimerOutput& operator=(const TimerOutput&) = delete;

    std::unique_ptr<Timer> timer;
};
