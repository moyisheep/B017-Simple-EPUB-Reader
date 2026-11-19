import re

with open('SimpleReader/VirtualDoc.cpp', 'r', encoding='utf-8') as f:
    content = f.read()

old = '''        std::string css = g_globalCSS;
        css += ":root,body,p,li,div,h1,h2,h3,h4,h5,h6,span, ul{line-height:" + std::to_string(g_cfg.line_height) + ";}\\n";

        timer.reset();
        TimerOutput::Instance().print();
        timer = std::make_unique<Timer>("【创建耗时】");

        auto doc = litehtml::document::createFromString(
            { html.c_str(), litehtml::encoding::utf_8 }, m_container.get(), litehtml::master_css, css);'''

new = '''        std::string css = g_globalCSS;
        css += ":root,body,p,li,div,h1,h2,h3,h4,h5,h6,span, ul{line-height:" + std::to_string(g_cfg.line_height) + ";}\\n";

        {
            FILE* f = _fsopen("C:\\\\Users\\\\MoYi-Sheep\\\\Desktop\\\\debug_log.txt", "a", _SH_DENYNO);
            if (f) {
                SYSTEMTIME st; GetLocalTime(&st);
                fprintf(f, "[%02d:%02d:%02d.%03d] [workerLoop] HTML length=%zu, doc_width=%.1f, page_mode=%d\\n", 
                    st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, 
                    html.size(), g_cfg.document_width, g_cfg.page_mode ? 1 : 0);
                fclose(f);
            }
        }

        timer.reset();
        TimerOutput::Instance().print();
        timer = std::make_unique<Timer>("【创建耗时】");

        auto doc = litehtml::document::createFromString(
            { html.c_str(), litehtml::encoding::utf_8 }, m_container.get(), litehtml::master_css, css);'''

if old in content:
    content = content.replace(old, new)
    with open('SimpleReader/VirtualDoc.cpp', 'w', encoding='utf-8') as f:
        f.write(content)
    print('Done')
else:
    print('Pattern not found')