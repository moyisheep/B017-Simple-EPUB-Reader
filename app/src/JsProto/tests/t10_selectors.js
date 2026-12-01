// t10_selectors — 选择器引擎：后代/子组合器、属性、伪类、matches/closest、
//                 getElementsByTagName / getElementsByClassName
var host = document.getElementById("sel-host");
host.innerHTML =
    '<section><div class="row" data-k="1"><span class="cell">A</span></div>' +
    '<div class="row"><span class="cell">B</span></div></section>';

__expect("descendant", host.querySelectorAll(".row .cell").length === 2);
__expect("child", host.querySelectorAll("section > div").length === 2);
__expect("attr", host.querySelectorAll("[data-k]").length === 1);
__expect("attr-eq", host.querySelectorAll('[data-k="1"]').length === 1);
__expect("first-child", host.querySelectorAll(".row:first-child").length === 1);
__expect("matches", host.querySelector(".row").matches(".row"));
__expect("closest", host.querySelector(".cell").closest(".row") !== null);
__expect("by-tag", host.getElementsByTagName("span").length === 2);
__expect("by-class", host.getElementsByClassName("cell").length === 2);
