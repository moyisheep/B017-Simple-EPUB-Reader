// t06_memlimit — 大分配触发 64MB 内存墙（JS_SetMemoryLimit）
var keep = [];
while (true) {
    // 每轮 ~8MB（1M 元素密集数组）→ 数轮内越墙 → 引擎抛 out of memory
    keep.push(new Array(1048576).fill(0));
}
// 到不了这里。C++ 侧断言：eval 返回 false；last_error 含 "memory"；进程存活。
