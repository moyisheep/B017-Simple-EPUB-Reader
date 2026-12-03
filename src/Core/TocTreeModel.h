// ============================================================================
// TocTreeModel —— 目录层级化纯逻辑（无 wx / 无平台依赖，单测可直接调用）
//
// 数据层已保证 OCFNavPoint.order 承载真实嵌套 depth（MOBI INDX tag4 /
// DjVu NAVM 嵌套配额 / EPUB 递归 level）。UI 侧只负责把平铺序列还原成
// 父子关系；本头提供唯一可测实现，三来源（EPUB/MOBI/DjVu/PDF/漫画）共用。
// ============================================================================
#pragma once

#include <cstddef>
#include <vector>

namespace toctree {

// 把平铺 depth 序列映射为父节点下标数组。
//   parents[i] == -1 表示挂在树根；
//   depth=k 的条目挂到最近 depth=k-1 的条目；
//   跳跃 depth（如 0 → 3）钳制到"当前最深+1"，保证不产生孤儿节点；
//   负 depth 按 0 处理。
//
// 实现：栈首哨兵 -1 代表根，stack[d] 保存最近 depth=d-1 的条目下标。
inline std::vector<int> build_parents(const std::vector<int>& depths)
{
    std::vector<int> parents(depths.size(), -1);
    std::vector<int> stack;
    stack.push_back(-1);   // stack[0] = 根哨兵；深度 0 的父即根
    for (size_t i = 0; i < depths.size(); ++i) {
        int d = depths[i];
        if (d < 0) d = 0;
        const int maxAllowed = static_cast<int>(stack.size()) - 1;
        if (d > maxAllowed) d = maxAllowed;   // 钳制跳跃，防孤儿
        stack.resize(static_cast<size_t>(d) + 1);
        parents[i] = stack.back();            // 父 = 最近 depth=d-1 的条目
        stack.push_back(static_cast<int>(i)); // 本条目成为下一层 depth+1 的父
    }
    return parents;
}

} // namespace toctree
