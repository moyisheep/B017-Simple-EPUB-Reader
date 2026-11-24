#pragma once

#include <string>
#define NOMINMAX
#include <Windows.h>
#include <Shlwapi.h>

#include <boost/algorithm/string.hpp>
#include <lunasvg\lunasvg.h>

#include "litehtml.h"
#include "EPUBBook.h"
#include "ReadingRecorder.h"
#include "ToolsWin.h"      // E2：documents_dir/CheckAllMenuItem/get_global_css/w2a 平台件


class AppBootstrap {
public:
    AppBootstrap();
    ~AppBootstrap();
    struct script_info
    {
        litehtml::element::ptr el;   // 只需要保留节点指针
    };

    void enableJS();
    void disableJS();
    void bind_host_objects();   // 新增
    //void make_tooltip_backend();
    void run_pending_scripts();


    void show_tooltip(const std::string html, int width);
    void hide_imageview();
    void hide_tooltip();
    void delayed_show_tooltip(std::string txt, unsigned width = 300, unsigned delayMs = 300);
    void cancel_delayed_tooltip();
    std::string extract_anchor(const char* href);

    litehtml::element::ptr find_link_in_chain(litehtml::element::ptr start);

    static bool skip_attr(const std::string& val);

    static std::string get_html(litehtml::element::ptr el);

    std::string html_of_anchor_paragraph(litehtml::document* doc, const std::string& anchorId);

    std::string get_html_of_image(litehtml::element::ptr start);

    void show_imageview(const litehtml::element::ptr& el);
    static std::string get_anchor_html(litehtml::document* doc, const std::string& anchor);
    struct TooltipPayload { std::string html; unsigned width; };
    // B4：tooltip 延迟定时器句柄口径 uintptr_t（plat::start_precise_timer），不再用 MMRESULT。
    std::uintptr_t m_tooltipTimer = 0;


    std::vector<script_info> m_pending_scripts;

    void copy_to_clipboard(HWND hwnd, std::wstring txt);

    // M4-B：程序化生成主页文档（文案走 lang::tr_or、配色按 theme::current()、
    // 字号按 GetDpiForWindow 缩放；总时长经 [ID_READING_TIME] token 注入）。
    // 主题/语言切换点、偏好设置应用后调用。
    void build_homepage();
    // B4：首页重构为"一本书"——把首页 HTML 包装成内存单章文档塞进主阅读容器
    // （g_cMain->m_doc，统一 has_doc 管线），复用选择/复制/查找/缩放/主题能力。
    // 无书兜底路径调用；g_states.homeActive 置位，isLoaded 保持 false。
    void build_homepage_in_main();
    // M4-B：主页可见（无书）时刷新总时长——总时长未变化则跳过重建。
    void refresh_homepage_time();

    //std::unique_ptr<js_runtime> m_jsrt;   // 替换裸 duk_context*
};




