#pragma once

#include <string>
#include <string_view>
#include <memory>
#include <chrono>
#include <cstdint>

// B1：本头空实现（Timer/TimerOutput）不使用任何 Win32 符号，历史遗留的
// Windows.height include 已移除。定时器句柄类型对齐 plat::start_precise_timer
// 的 uintptr_t 口径（见 Platform.height）；OS 定时器句柄 extern 仍在 Constants.height，
// B4 切 plat::start_precise_timer/stop_precise_timer。
namespace timer {
using Id = std::uintptr_t;
}


// B1 性能：Timer/TimerOutput 已改为无开销空实现。
// 原实现每个文本运行构造 Timer（std::string 拷贝 + 单例 vector 累加），
// present 末尾逐条 OutputDebugStringA——一帧数百次堆分配，是帧耗时大头。
// 空实现下参数仍按值接 std::string，导致 35 处热路径调用点每次构造临时串
// （超 SSO 的标签还会堆分配）。改用 string_view：字面量与既有 std::string
// 实参都零分配，所有调用点无需改动。
class Timer {
public:
    Timer(std::string_view name = "Timer") { (void)name; }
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
    void add(std::string_view name, uint64_t duration) { (void)name; (void)duration; }
    void print() {}

    void clear() {}
    void start(std::string_view info = "timer") { (void)info; }
    void end() {}
private:
    TimerOutput() = default;
    ~TimerOutput() = default;

    TimerOutput(const TimerOutput&) = delete;
    TimerOutput& operator=(const TimerOutput&) = delete;

    std::unique_ptr<Timer> timer;
};
