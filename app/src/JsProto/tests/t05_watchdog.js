// t05_watchdog — 死循环触发执行看门狗（回调阶段预算 500ms）
// 设计：docs/analysis/jsproto-design.md 第 3 节
function infiniteLoop() {
    while (true) {} // 死循环：看门狗应在 ~500ms 后返回 1 中止执行
}
setTimeout(infiniteLoop, 0);
// 本行之后不应再安排其他回调：中止后泵循环继续，但本表已空。
// C++ 侧断言：pump 恰触发 1 次回调；last_error 含 "interrupted"；进程存活。
