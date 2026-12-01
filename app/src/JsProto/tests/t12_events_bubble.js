// t12_events_bubble — 事件冒泡 / stopPropagation / dispatchEvent / DOMContentLoaded
var outer = document.getElementById("ev-outer");
var inner = document.getElementById("ev-inner");
var outerSaw = false;

outer.addEventListener("click", function (ev) {
    outerSaw = true;
    outer.textContent += " outer-saw";
});

// 第一次：内部阻止冒泡，外层不应看到（一次性停止监听）
var stopInner = function (ev) {
    ev.stopPropagation();
};
inner.addEventListener("click", stopInner);
inner.dispatchEvent(new Event("click", { bubbles: true }));
__expect("bubble-stopped", !outerSaw);

// 第二次：摘除停止监听后再派发，外层冒泡处理器应执行
inner.removeEventListener("click", stopInner);
inner.dispatchEvent(new Event("click", { bubbles: true }));
__expect("bubble-outer-saw", outer.textContent.indexOf("outer-saw") >= 0);

// DOMContentLoaded：初始脚本注册后由管线在 eval 结束后派发
document.addEventListener("DOMContentLoaded", function () {
    __expect("dom-ready-fired", true);
});
