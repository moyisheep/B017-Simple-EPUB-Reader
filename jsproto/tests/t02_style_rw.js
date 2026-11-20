// t02_style_rw — element.style 读写，C++ 侧直接读 Node.style map 读回
var content = document.getElementById("content");

// 写入（camelCase 属性名 P0 原样记录，不做 kebab 转换）
content.style.color = "red";
content.style.fontSize = "14px";
content.style.display = "block";
__expect("style-read", content.style.color === "red");
__expect("style-read-2", content.style.fontSize === "14px");

// DOM 语义：赋空串 = 移除
content.style.display = "";
__expect("style-removed", content.style.display === "");

// 未设属性读回空串（DOM style 一致行为）
__expect("style-unset-empty", content.style.marginTop === "");

// trim 语义：值两侧空白被裁掉（最终值 blue，C++ 侧断言依赖此值）
content.style.color = "  blue  ";
__expect("style-trimmed", content.style.color === "blue");

// style 对象身份：多次访问同一对象
__expect("style-identity", content.style === content.style);
