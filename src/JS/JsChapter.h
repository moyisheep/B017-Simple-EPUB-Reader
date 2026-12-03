// JsChapter.h — 章节 JS 执行入口（主项目侧接线）
//
// 职责：把章节 HTML 中的 <script> 交给 quickjs-ng 沙箱执行，脚本对 DOM 的
// 修改（textContent / className / style.*）回写到 HTML，再交给 litehtml 排版。
// 沙箱参数沿用 jsproto 原型：初始脚本 2s、回调 500ms、内存 64MB、栈 1MB，
// 不注册任何文件/网络/进程绑定。默认由 AppSettings::enableJS 控制开关。
#pragma once

#include <cstddef>
#include <string>

namespace srjs {

struct ChapterResult {
    std::string html;              // 处理后的章节 HTML（可直接交给 createFromString）
    bool        executed = false;  // 是否确实执行了脚本
    bool        changed  = false;  // HTML 是否发生变化
    std::size_t script_count  = 0;
    std::size_t console_lines = 0;
    std::string error;             // 脚本错误（不致命，阅读器继续渲染）
};

// enable=false 时原样返回，零解析开销。
ChapterResult run_chapter_scripts(const std::string& html, bool enable);

} // namespace srjs
