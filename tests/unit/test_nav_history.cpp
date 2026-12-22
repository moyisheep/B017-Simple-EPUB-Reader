// test_nav_history —— SIMP-9 正文链接返回栈（纯模型，无 I/O、无 wx）。
//
// 锁死的语义：
//   1) 后进先出：A→B→C 三次压栈，弹出顺序必须是 C、B、A；
//   2) 同一点重复压栈被忽略（回调重入/连点同一条链接不该塞满栈）；
//   3) 只有像素量不同也算不同点（反向用例：别把去重做成"同章即合并"）；
//   4) 深度上限 32：超出后丢**最旧**的，最近 32 条完整保留；
//   5) 空栈 pop 返回 false（边界，不崩）。
#include "NavHistory.h"

#include <cstdio>
#include <string>

namespace {

int g_pass = 0;
int g_fail = 0;

void check(bool ok, const std::string& what)
{
    if (ok) {
        ++g_pass;
    } else {
        ++g_fail;
        std::printf("FAIL: %s\n", what.c_str());
    }
}

navhist::Point make_point(int spine, float ratio, int pixel)
{
    navhist::Point p;
    p.spine = spine;
    p.ratio = ratio;
    p.pixelOffset = pixel;
    p.charOffset = pixel * 3;
    p.snippet = "s" + std::to_string(pixel);
    p.fingerprint = "f" + std::to_string(pixel);
    return p;
}

void case_lifo()
{
    std::printf("[case] 后进先出\n");
    navhist::Stack stack;
    check(stack.empty() && stack.size() == 0, "新栈为空");
    check(stack.push(make_point(0, 0.1f, 100)), "第一次压栈成功");
    check(stack.push(make_point(1, 0.2f, 200)), "第二次压栈成功");
    check(stack.push(make_point(2, 0.3f, 300)), "第三次压栈成功");
    check(stack.size() == 3, "压 3 条后深度为 3");

    navhist::Point out;
    check(stack.pop(out) && out.spine == 2 && out.pixelOffset == 300, "第一次弹出是 C（spine=2, 300）");
    check(stack.pop(out) && out.spine == 1 && out.pixelOffset == 200, "第二次弹出是 B（spine=1, 200）");
    check(stack.pop(out) && out.spine == 0 && out.pixelOffset == 100, "第三次弹出是 A（spine=0, 100）");
    check(stack.empty(), "弹空后栈为空");
    std::printf("  弹出序列 300→200→100，剩余 %d\n", stack.size());
}

void case_dedupe()
{
    std::printf("[case] 同点去重 / 仅像素不同算不同点\n");
    navhist::Stack stack;
    const navhist::Point a = make_point(0, 0.5f, 400);
    check(stack.push(a), "首次压入成功");
    check(!stack.push(a), "同一点重复压入被忽略");
    check(stack.size() == 1, "重复压入后深度仍为 1");

    // 反向用例：章号与比例相同、只有滚动量不同 → 必须是两个点。
    navhist::Point b = a;
    b.pixelOffset = 401;
    check(stack.push(b), "仅像素不同的点可以压入");
    check(stack.size() == 2, "两个不同点深度为 2");

    // 反向用例：比例差异 1e-3（超过 1e-4 阈值）也算不同点。
    navhist::Stack s2;
    navhist::Point c = make_point(1, 0.500f, 10);
    navhist::Point d = make_point(1, 0.501f, 10);
    s2.push(c);
    check(s2.push(d), "比例差 1e-3 视为不同点");
    check(s2.size() == 2, "比例阈值判定生效");
}

void case_overflow()
{
    std::printf("[case] 深度上限 32：丢最旧的\n");
    navhist::Stack stack;
    for (int i = 0; i < 40; ++i) stack.push(make_point(i % 7, 0.01f * static_cast<float>(i), i));
    check(stack.size() == navhist::Stack::kMaxDepth, "深度停在 32");
    check(navhist::Stack::kMaxDepth == 32, "上限口径就是 32");

    int first = -1;
    int last = -1;
    int count = 0;
    navhist::Point out;
    while (stack.pop(out)) {
        if (first < 0) first = out.pixelOffset;
        last = out.pixelOffset;
        ++count;
    }
    std::printf("  弹出 %d 条：首 %d（最新）、末 %d（最旧保留）\n", count, first, last);
    check(count == 32, "总共只保留 32 条");
    check(first == 39, "最新一条是第 39 次压入");
    check(last == 8, "最旧保留的是第 8 次压入（0..7 被丢弃）");
}

void case_empty_and_clear()
{
    std::printf("[case] 边界：空栈弹出 / 清空\n");
    navhist::Stack stack;
    navhist::Point out;
    check(!stack.pop(out), "空栈弹出返回 false");
    stack.push(make_point(3, 0.9f, 900));
    stack.clear();
    check(stack.empty() && stack.size() == 0, "clear 后为空");
    check(!stack.pop(out), "clear 后弹出仍返回 false");
}

} // namespace

int main()
{
    std::printf("test_nav_history（SIMP-9 返回栈模型）\n");
    case_lifo();
    case_dedupe();
    case_overflow();
    case_empty_and_clear();
    std::printf("%s：%d 通过，%d 失败\n", g_fail == 0 ? "OK" : "FAILED", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
