// t09_node_crud — appendChild / insertBefore / removeChild / replaceChild /
//                 cloneNode / contains 全套节点增删改
var host = document.getElementById("crud-host");

var a = document.createElement("p"); a.textContent = "kept";
var b = document.createElement("p"); b.textContent = "gone";
var c = document.createElement("p"); c.textContent = "added";
host.appendChild(a);
host.appendChild(b);
host.insertBefore(c, b);   // a, c, b
host.removeChild(b);       // a, c
var d = document.createElement("p"); d.textContent = "repl";
host.replaceChild(d, c);   // a, d

__expect("children-2", host.children.length === 2);
__expect("first-text", host.firstChild.textContent === "kept");
__expect("contains", host.contains(d));

var clone = a.cloneNode(true);
__expect("clone-text", clone.textContent === "kept");
__expect("clone-not-linked", !host.contains(clone));
