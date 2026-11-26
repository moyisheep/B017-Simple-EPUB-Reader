// t08_inner_html — innerHTML 读写 / outerHTML 替换 / createElementNS
var host = document.getElementById("ih-host");

host.innerHTML = '<span class="x">Hi</span><em>there</em>';
__expect("innerhtml-read", host.innerHTML.indexOf('class="x"') >= 0);
__expect("innerhtml-text", host.textContent === "Hithere");

// outerHTML 替换首个子节点
host.firstChild.outerHTML = '<strong class="y">replaced</strong>';
__expect("outerhtml", host.innerHTML.indexOf('class="y"') >= 0);

// createElementNS：命名空间记录到 namespaceURI
var m = document.createElementNS("http://www.w3.org/1998/Math/MathML", "math");
m.id = "math-ns";
host.appendChild(m);
__expect("ns-uri", m.namespaceURI === "http://www.w3.org/1998/Math/MathML");
