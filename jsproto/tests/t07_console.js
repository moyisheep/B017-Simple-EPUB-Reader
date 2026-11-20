// t07_console — console 输出捕获（console.log/warn/error/info → C++ 缓冲）
console.log("hello", 42);            // 期望捕获 "[log] hello 42"（参数空格拼接）
console.warn("careful");             // "[warn] careful"
console.error("bad!", { a: 1 });     // "[error] bad! [object Object]"
console.info("info here");           // "[info] info here"

// 沙箱自证：无 print、无 std 模块（js_std_add_helpers 未注册）
__expect("no-print-global", typeof print === "undefined");
__expect("no-fetch-global", typeof fetch === "undefined");
__expect("no-require-global", typeof require === "undefined");
