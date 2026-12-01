// t11_class_attrs — classList / attributes 全操作 / dataset
var host = document.getElementById("attr-host");

host.classList.add("on");
host.classList.add("off");
host.classList.remove("off");
__expect("classlist-contains", host.classList.contains("on"));
__expect("classlist-not", !host.classList.contains("off"));
__expect("classlist-length", host.classList.length === 1);

host.setAttribute("data-k", "v2");
host.setAttribute("title", "T");
__expect("attr-get", host.getAttribute("data-k") === "v2");
__expect("attr-has", host.hasAttribute("title"));
host.removeAttribute("title");
__expect("attr-removed", !host.hasAttribute("title"));

host.dataset.extra = "z";
__expect("dataset", host.getAttribute("data-extra") === "z");
__expect("attr-nameditem", host.attributes.getNamedItem("data-k").value === "v2");
