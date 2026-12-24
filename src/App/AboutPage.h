#pragma once

// ============================================================
// AboutPage.height —— 关于页 HTML 模板（纯数据绑定，零 wx / 零 Book 依赖）
// 信息源：CMakeLists.txt project(SimpleReader VERSION 1.0.0)
//         构建期宏 SR_APP_VERSION / SR_BUILD_TYPE（platform  PUBLIC definitions）
//         LICENSE（MIT）/ NOTICE（第三方组件清单）
// 文案源：assets/lang/{zh-CN,en-US}.lang 的 about.* 键（由宿主经 lang::tr 注入；
//         无 lang 环境时用本文件内建双语回退，便于无头单测）。
// ============================================================

#include <string>
#include <vector>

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

// 从 NOTICE 全文里抽出「Required attribution text (verbatim)」那一段（纯函数，便于单测）。
// 关于页的 FreeType 致谢串必须与 NOTICE 同源，不能在代码里另抄一份（两处维护必然漂移）。
// 找不到标记、或段内没有内容时返回空串——调用方不得用空结果去编造一条致谢。
std::string attribution_from_notice_text(const std::string& notice);

// 读 UTF-8 路径的文本文件（不存在/读失败返回空串）。路径由调用方给，便于单测造样本。
std::string notice_text_from_path(const std::string& path);

// <exe>/NOTICE —— 声明文件由 cmake/deploy_licenses.cmake 随构建产物落盘。
// 缺失返回空串：调用方必须如实显示「没有」，不得用内置摘要冒充完整条款。
std::string notice_text_from_file();

// NOTICE 里的一条组件（「名字 …… 许可证 / 版权」这种带点引线的行）。
struct NoticeComponent {
    std::string name;
    std::string license;
};

// 从 NOTICE 文本解析组件条目。判据是「行内出现 3 个及以上连续点」，点前是名字、
// 点后是许可证/版权 —— 组件清单因此只有 NOTICE 一个来源，页面上不再手写第二份
// （曾经手写过，结果漏了 10 个真进二进制的组件、多列了 3 个已移除的依赖）。
std::vector<NoticeComponent> components_from_notice_text(const std::string& notice);

// 「随包第三方组件 N 个：A、B、…」一行，N 由上面解析结果得来。
std::string components_summary_line(const std::vector<NoticeComponent>& components);

// 关于页的第三方段：组件数 + 名单 + FTL 强制致谢串 + 指向全文的入口。
// notice 为空时返回明确的「NOTICE 缺失」文案（不许留白）。
std::string notice_paragraph_from_notice_text(const std::string& notice, bool english);

} // namespace aboutpage
