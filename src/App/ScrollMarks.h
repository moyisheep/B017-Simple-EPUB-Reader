// ============================================================================
// ScrollMarks —— 滚动条轨道上的章节分隔刻度（纯几何，无 wx / 无 IO）
//
// 输入是每章的全局起始坐标（BookMetrics::prefix）与全书总高，输出是轨道像素
// 上的刻度。密度自适应：相邻刻度在轨道上不足 minGapPx 时合并成一条，并记下
// 被合并的章数——1000+ 章的书上不会糊成一片，10 章的书上位置仍然精确。
//
// 归一化口径只有一条：norm = prefix[i] / total ∈ [0,1]，轨道像素 = round(norm ×
// trackPx)。刻度位置与章节起始偏移必须一致（误差 ≤1px），这一条由单测锁住。
// ============================================================================
#pragma once

#include <vector>

namespace scrollmarks {

struct Mark {
    double norm = 0.0;   // 章的起始归一化位置 [0,1]
    int trackPx = 0;     // 轨道像素位置（round(norm × trackPx)）
    int spine = 0;       // 该组第一章的 spine 序号（hover 显示章名用）
    int count = 1;       // 该组代表的章数（>1 表示密度合并）
};

// prefixes[i] = 第 i 章起始全局坐标（长度 = 章数），total = 全书总高。
// 第 0 章起点（=0）不画；trackPx ≤ 1、total ≤ 0 或章数 < 2 时返回空。
// minGapPx：相邻刻度的最小像素间距（≥2 才不至于糊成一条）。
std::vector<Mark> chapter_marks(const std::vector<double>& prefixes, double total,
                                int trackPx, int minGapPx = 3);

// 给定轨道像素位置，返回它所属（或之上最近）的刻度下标；无刻度返回 -1。
// 供 hover 提示用：光标在两道刻度之间时指向「当前所在的章」。
int mark_at(const std::vector<Mark>& marks, int trackPx);

} // namespace scrollmarks
