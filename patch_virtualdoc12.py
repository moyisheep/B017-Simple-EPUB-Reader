import re

with open('SimpleReader/VirtualDoc.cpp', 'r', encoding='utf-8') as f:
    content = f.read()

old = '''        doc->render(g_cfg.page_mode ? g_cfg.page_content_w() : g_cfg.document_width);

        {
            FILE* f = _fsopen("C:\\\\Users\\\\MoYi-Sheep\\\\Desktop\\\\debug_log.txt", "a", _SH_DENYNO);
            if (f) {
                SYSTEMTIME st; GetLocalTime(&st);
                fprintf(f, "[%02d:%02d:%02d.%03d] [workerLoop] doc rendered\\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
                fclose(f);
            }
        }

        /* ---------- 5. 高度记账 ---------- */

        const float h = doc->height();'''

new = '''        doc->render(g_cfg.page_mode ? g_cfg.page_content_w() : g_cfg.document_width);

        {
            FILE* f = _fsopen("C:\\\\Users\\\\MoYi-Sheep\\\\Desktop\\\\debug_log.txt", "a", _SH_DENYNO);
            if (f) {
                SYSTEMTIME st; GetLocalTime(&st);
                if (doc->root()) {
                    auto root = doc->root();
                    fprintf(f, "[%02d:%02d:%02d.%03d] [workerLoop] doc rendered, height=%.1f, root placement: x=%.1f y=%.1f w=%.1f h=%.1f\\n", 
                        st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, 
                        static_cast<float>(doc->height()),
                        static_cast<float>(root->get_placement().x),
                        static_cast<float>(root->get_placement().y),
                        static_cast<float>(root->get_placement().width),
                        static_cast<float>(root->get_placement().height));
                    for (const auto& c : root->children()) {
                        if (c) {
                            auto plc = c->get_placement();
                            const char* tag = c->get_tagName();
                            fprintf(f, "[%02d:%02d:%02d.%03d] [workerLoop]   child tag=%s placement: x=%.1f y=%.1f w=%.1f h=%.1f\\n",
                                st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
                                tag ? tag : "null",
                                static_cast<float>(plc.x), static_cast<float>(plc.y),
                                static_cast<float>(plc.width), static_cast<float>(plc.height));
                        }
                    }
                }
                fclose(f);
            }
        }

        /* ---------- 5. 高度记账 ---------- */

        const float h = doc->height();'''

if old in content:
    content = content.replace(old, new)
    with open('SimpleReader/VirtualDoc.cpp', 'w', encoding='utf-8') as f:
        f.write(content)
    print('Done')
else:
    print('Pattern not found')