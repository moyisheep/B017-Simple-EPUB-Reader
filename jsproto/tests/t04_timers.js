// t04_timers — setTimeout / setInterval / clearTimeout / clearInterval
var tlog = document.getElementById("timer-log");
var klog = document.getElementById("tick-log");

// 单次定时器：到期追加 "A"（恰好一次）
setTimeout(function () { tlog.textContent += "A"; }, 100);

// 被取消的定时器：不得执行（不得出现 "X"）
var cancelled = setTimeout(function () { tlog.textContent += "X"; }, 400);
clearTimeout(cancelled);

// 间隔定时器：恰 3 拍后自清（恰三个 "I"）
var ticks = 0;
var iv = setInterval(function () {
    ticks++;
    klog.textContent += "I";
    if (ticks >= 3) clearInterval(iv);
}, 50);

// JS 侧自证（泵结束时机由 C++ 控制，这两个断言在 C++ pump 完成后应已执行）
setTimeout(function () { __expect("timeout-fired-once", tlog.textContent === "A"); }, 150);
setTimeout(function () { __expect("interval-exact-3", klog.textContent === "III"); }, 250);

// 说明：clearInterval/clearTimeout 操作同一张表；对已移除的 id 幂等（无副作用）。
// 混用幂等清理在 t05/t04 各自的 fresh 环境中不宜再对存活定时器操作，避免误杀。
