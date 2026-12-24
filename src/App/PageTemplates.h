// PageTemplates.height —— 静态页面模板（方案 1b）。
//
// 页面字面量迁至 <exe>/ui/pages/<name>.html（源码 assets/ui/pages），运行时读取，
// 改版式/文案无需重编译。动态内容（版本号、错误文案、快捷键表等）由调用方
// 作为 {{变量}} 注入；模板是唯一来源，缺失时调用方展示 missing_page() 提示页。
#pragma once

#include <string>
#include <utility>
#include <vector>

namespace page_templates {

// 读取 <exe>/ui/pages/<name>.html；缺失返回空串。name 仅允许 [a-z0-9_-]。
std::string load(const std::string& name);

// 替换 {{key}}（单次扫描：替换结果不再参与匹配）。
// 模板为空或缺少 required_marker（如 "{{body}}"）时返回空串，供调用方兜底。
std::string render(const std::string& tpl, const char* required_marker,
                   const std::vector<std::pair<std::string, std::string>>& vars);

// 模板缺失提示页：显示页面名与期望路径，便于定位部署问题。
std::string missing_page(const std::string& name);

} // namespace page_templates
