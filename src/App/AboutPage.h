#pragma once

// ============================================================
// AboutPage.h —— 关于页 HTML 模板（纯数据绑定，零 wx / 零 Book 依赖）
// 信息源：CMakeLists.txt project(SimpleReader VERSION 1.0.0)
//         构建期宏 SR_APP_VERSION / SR_BUILD_TYPE（platform  PUBLIC definitions）
//         LICENSE（MIT）/ NOTICE（第三方组件清单）
// 文案源：assets/lang/{zh-CN,en-US}.lang 的 about.* 键（由宿主经 lang::tr 注入；
//         无 lang 环境时用本文件内建双语回退，便于无头单测）。
// ============================================================

#include <string>

namespace aboutpage {

struct AboutVars {
    std::string title;
    std::string version_label;
    std::string version;
    std::string build_label;
    std::string build;
    // PDF 未启用时附在 build 行末的一句说明（启用时为空串）：
    // 由配置期 -DSR_SKIP_PDF=ON 注入的 SR_HAS_PDFIUM=0 决定，用户可见。
    std::string pdf_status_note;
    std::string description_label;
    std::string description;
    std::string license_label;
    std::string license;
    std::string notice_label;
    std::string notice;
    std::string copyright;
    std::string lang;        // 用于 <html lang="...">
};

// 内建双语回退变量（纯函数，不读 lang 表）。动态字段保持原文，
// 由 about_page_html(const AboutVars&) 统一转义——便于单测注入恶意串验证。
AboutVars make_vars(bool english);

// 用当前语言（lang::current_code()）生成变量：lang 表命中则覆盖内建回退。
// 仅 app_wx 需要；无头单测请用 make_vars(bool)。
AboutVars vars_from_lang();

// 纯函数：读取 <exe>/ui/pages/about.html 并替换 {{key}} + 转义动态字段；
// 模板缺失时返回“模板缺失”提示页。
// 断言保障：模板内不会出现残留 "{{"。
std::string about_page_html(const AboutVars& v);

// 便捷入口：当前语言的完整关于页 HTML（供 WxMainPortable 接线）。
std::string about_page_html();

// 与 htmlpanel::escape_html 同语义（& < > " '），单独暴露便于单测。
std::string escape_html(const std::string& s);

} // namespace aboutpage
