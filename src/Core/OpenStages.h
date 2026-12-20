// OpenStages.h —— 「打开一本书」分段计时的打点器（header-only，thread_local）。
//
// 四段口径（权威说明见 docs/open-timing-2026-12-20.md）：
//   解包 unpack : open_book 提交 → 容器/文件内容就绪（ZIP 中央目录、RAR 索引、
//                 PDB 记录索引、CHM ITSF 目录、DjVu/PDF 文档打开；
//                 TXT/MD/HTML 无容器，= 读入文件 + 编码探测）。
//   解析 parse  : 容器就绪 → Book::load() 返回（OPF/spine/TOC/元数据/章节划分）。
//   排版 layout : Book::load() 返回 → 首个排版文档可用（doc 就绪）。
//   首帧 frame  : doc 就绪 → 这一帧真正画完（on_paint 出口）。
//
// 只在 SR_TRACE=open 诊断模式下有输出（App 层门控）。打点本身无条件记录，
// 代价是每次开书 3 次 steady_clock::now()；未 begin() 时 mark_unpacked() 空转，
// 因此解析器可以在任意 load() 路径上安全调用，正常运行不产生日志、不写文件。
//
// 解析器一侧只有一个插入点：容器就绪、准备开始解析元数据处调 mark_unpacked()。
// 其余两段由 App 层在 load() 返回处与首个文档落地处闭合，解析器不需要知道
// 计时结果的去向。
#pragma once

#include <chrono>

namespace openstage {

using Clock = std::chrono::steady_clock;

inline thread_local bool tActive = false;
inline thread_local Clock::time_point tBegin{};
inline thread_local Clock::time_point tUnpacked{};
inline thread_local double tUnpackMs = -1.0;

// 开书起点（worker 线程上、进入 BookFactory::create 之前）。
inline void begin() {
    tActive = true;
    tBegin = Clock::now();
    tUnpacked = Clock::time_point{};
    tUnpackMs = -1.0;
}

// 容器/文件内容就绪，解包段在此闭合。重复调用保留第一次的值（幂等）。
inline void mark_unpacked() {
    if (!tActive || tUnpackMs >= 0.0) return;
    tUnpacked = Clock::now();
    tUnpackMs = std::chrono::duration<double, std::milli>(tUnpacked - tBegin).count();
}

// 解包段毫秒数；-1 = 该解析器没有打点（load 失败或走了不经过容器的路径）。
inline double unpack_ms() { return tUnpackMs; }

// 解析段毫秒数（在 load() 返回后立刻取）；-1 = 没有解包打点可作起点。
inline double parse_ms() {
    if (!tActive || tUnpackMs < 0.0) return -1.0;
    return std::chrono::duration<double, std::milli>(Clock::now() - tUnpacked).count();
}

// 本次开书计时结束（读完两个数值后调用，避免残留状态被下一次误读）。
inline void end() {
    tActive = false;
    tUnpacked = Clock::time_point{};
    tUnpackMs = -1.0;
}

} // namespace openstage
