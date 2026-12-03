// t13_uaf_reentry — 回调内自删的 UAF 回归（closure §6 残留#1）
// 1) setTimeout 回调内 clearTimeout(自己)：pump_timers 执行 JS_Call 期间
//    表内唯一引用被 timer_cancel 释放 → 修复前为 UAF/间歇崩溃。
// 2) setInterval 第 2 拍 clearInterval(自己)：同路径的重复触发形态。
// 3) 事件监听器回调内 removeEventListener(自身)：dispatch_event 遍历期间
//    表内引用被释放 → 修复前后续 JS_Call 悬垂。
var tlog = document.getElementById("timer-log");
var inner = document.getElementById("ev-inner");

// 1) 单次定时器自清
var selfId = setTimeout(function () {
    tlog.textContent += "S";
    clearTimeout(selfId); // 自删：释放正在执行的函数对象
}, 30);

// 2) 间隔定时器第 2 拍自清（恰两个 "I"）
var ticks = 0;
var iv = setInterval(function () {
    ticks++;
    tlog.textContent += "I";
    if (ticks >= 2) clearInterval(iv);
}, 20);

// 3) 监听器自删：第一次派发触发并摘除，第二次派发不应再触发
var evFired = 0;
function onEv(e) {
    evFired++;
    inner.textContent += "E";
    inner.removeEventListener("click", onEv);
}
inner.addEventListener("click", onEv);
inner.dispatchEvent(new Event("click", { bubbles: false }));
inner.dispatchEvent(new Event("click", { bubbles: false }));
__expect("event-self-removed", evFired === 1);

// 定时器侧断言在泵结束前挂上（C++ pump_until_quiet 后校验）
setTimeout(function () {
    var s = tlog.textContent;
    __expect("self-timeout-fired", s.indexOf("S") >= 0);
    __expect("interval-exact-2", s.split("I").length - 1 === 2);
}, 100);
