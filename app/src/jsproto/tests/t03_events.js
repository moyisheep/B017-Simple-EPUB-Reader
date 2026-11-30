// t03_events — addEventListener('click') + C++ 侧 dispatch_click 派发
var a = document.getElementById("btn-a");
var b = document.getElementById("btn-b");

// 处理器 A：改 style（不 preventDefault）
a.addEventListener("click", function (ev) {
    __expect("event-type", ev.type === "click");
    __expect("event-target-a", ev.target === a);
    __expect("event-client", ev.clientX === 10 && ev.clientY === 20);
    a.style.background = "yellow";
});

// 处理器 B：改 textContent 并 preventDefault
b.addEventListener("click", function (ev) {
    b.textContent = "clicked B";
    ev.preventDefault();
});

// 不支持的类型 → 软失败（console.warn，不抛错）
a.addEventListener("mouseover", function () {});

// dispatch 的返回值/副作用断言在 C++（run_case t03_events）：
//   dispatch_click(btn-a) → false，style.background == yellow
//   dispatch_click(btn-b) → true，textContent == "clicked B"
//   dispatch_click(未注册 li) → false，无副作用
