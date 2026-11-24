#pragma once

struct AppStates {


    // ---- 状态机 ----

    bool isLoaded = false;

    // B4：首页伪书标记——首页 HTML 已包装为内存单章文档塞进主阅读容器
    // （g_cMain->m_doc，统一 has_doc 管线）。true 时视图为首页兜底，不是书籍。
    bool homeActive = false;

};