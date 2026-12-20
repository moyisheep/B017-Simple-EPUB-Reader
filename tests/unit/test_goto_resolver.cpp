// test_goto_resolver.cpp —— 快速跳转（Ctrl+G）输入解析回归。
//
// 锁三件事：
//   1. 三种输入各自解析成什么（页码 / 百分比 / 章节号）；
//   2. **纯数字的歧义口径**：页族书给「页码 + 章节号」两个候选、默认页码；
//      流式书只给章节号（百分比必须带 %，否则「35」= 第 35 章）；
//   3. 越界与不可识别输入给出人话错误、不产生候选（不崩不跳）。
#include <cstdio>

#include "GotoResolver.h"

namespace {

int g_fail = 0;
int g_pass = 0;

void check(bool ok, const char* what)
{
    if (ok) {
        ++g_pass;
        return;
    }
    std::printf("[FAIL] %s\n", what);
    std::fflush(stdout);
    ++g_fail;
}

} // namespace

int main()
{
    using goto_jump::Kind;

    // ---- 页族书（573 页 / 20 章）------------------------------------------
    {
        const auto r = goto_jump::resolve("300", true, 573, 20);
        check(r.ok(), "页族书纯数字：有候选");
        check(r.candidates.size() == 1, "页族书纯数字：300 > 章节数 20，只给页码候选");
        check(r.candidates.size() == 1 && r.candidates[0].kind == Kind::page && r.candidates[0].page == 300,
              "页族书纯数字：候选是第 300 页");
        check(goto_jump::default_candidate_index(r, true) == 0, "页族书纯数字：默认选中页码");

        const auto both = goto_jump::resolve("12", true, 573, 20);
        check(both.ok() && both.candidates.size() == 2, "页族书 12：同时给页码与章节号两种解释");
        check(both.candidates.size() == 2 && both.candidates[0].kind == Kind::page &&
                  both.candidates[1].kind == Kind::chapter,
              "页族书 12：候选顺序为页码、章节号");
        check(goto_jump::default_candidate_index(both, true) == 0, "页族书 12：默认页码");
    }

    // ---- 流式书（1200 章）-------------------------------------------------
    {
        const auto r = goto_jump::resolve("900", false, 0, 1200);
        check(r.ok() && r.candidates.size() == 1, "流式书纯数字：只给章节候选");
        check(r.candidates[0].kind == Kind::chapter && r.candidates[0].chapter == 900,
              "流式书 900：第 900 章");
        check(goto_jump::default_candidate_index(r, false) == 0, "流式书纯数字：默认章节");

        const auto pct = goto_jump::resolve("35%", false, 0, 1200);
        check(pct.ok() && pct.candidates.size() == 1, "流式书 35%：给百分比候选");
        check(pct.candidates[0].kind == Kind::percent, "流式书 35%：候选类型是百分比");
        check(pct.candidates[0].ratio > 0.3499 && pct.candidates[0].ratio < 0.3501,
              "流式书 35%：比例 = 0.35");

        const auto cn = goto_jump::resolve("第900章", false, 0, 1200);
        check(cn.ok() && cn.candidates.size() == 1 && cn.candidates[0].kind == Kind::chapter &&
                  cn.candidates[0].chapter == 900,
              "第900章：第 900 章");

        const auto hui = goto_jump::resolve("第12回", false, 0, 1200);
        check(hui.ok() && hui.candidates[0].chapter == 12, "第12回：第 12 章（回等同章）");
    }

    // ---- 越界与不可识别（每条都要求：无候选 + 有人话原因）--------------------
    {
        const auto zero = goto_jump::resolve("0", true, 573, 20);
        check(!zero.ok() && !zero.error.empty(), "0：无候选且有原因");

        const auto huge = goto_jump::resolve("99999", true, 573, 20);
        check(!huge.ok() && !huge.error.empty(), "99999：无候选且有原因");

        const auto abc = goto_jump::resolve("abc", false, 0, 1200);
        check(!abc.ok() && !abc.error.empty(), "abc：无候选且有原因");

        const auto pct_big = goto_jump::resolve("200%", false, 0, 1200);
        check(!pct_big.ok(), "200%：越界");

        const auto pct_zero = goto_jump::resolve("0%", false, 0, 1200);
        check(!pct_zero.ok(), "0%：越界");

        const auto empty = goto_jump::resolve("   ", false, 0, 1200);
        check(!empty.ok() && !empty.error.empty(), "空白输入：提示而不是跳转");

        // 反向用例：合法的第 1 页必须通过（防止「全部拒绝」也能通过上面的断言）
        const auto first = goto_jump::resolve("1", true, 573, 20);
        check(first.ok() && first.candidates[0].page == 1, "1：第 1 页合法");
    }

    if (g_fail == 0) std::printf("test_goto_resolver: OK (%d checks)\n", g_pass);
    return g_fail == 0 ? 0 : 1;
}
