// t01_dom_query — getElementById / querySelectorAll 命中与未命中
// C++ 侧断言见 main.cpp run_case("t01_dom_query")

// querySelectorAll：tag / class / id / tag.class / 多组逗号
__expect("qsa-tag", document.querySelectorAll("p").length === 3);
__expect("qsa-class", document.querySelectorAll(".toc-item").length === 2);
__expect("qsa-id", document.querySelectorAll("#note-1").length === 1);
__expect("qsa-compound", document.querySelectorAll("p.para").length === 2);
__expect("qsa-multi", document.querySelectorAll("h1, span").length === 2);
__expect("qsa-wildcard-class", document.querySelectorAll("*.para").length === 2);
__expect("qsa-miss", document.querySelectorAll(".no-such-class").length === 0);
__expect("qsa-miss-tag", document.querySelectorAll("table").length === 0);

// getElementById：命中 / 未命中（null）
var note = document.getElementById("note-1");
__expect("geb-hit", !!note);
__expect("geb-miss", document.getElementById("no-such-id") === null);

// textContent 写 → C++ 侧读回（readback 断言在 C++）
note.textContent = "changed by JS";

// DOM 身份语义：同一节点从不同路径取到同一对象
__expect("identity", document.querySelectorAll("#note-1")[0] === note);
// document.body 指向 mini-DOM 根
__expect("body-present", !!document.body);
