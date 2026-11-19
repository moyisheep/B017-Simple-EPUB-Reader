import re

with open('SimpleReader/RenderHost.cpp', 'r', encoding='utf-8') as f:
    content = f.read()

old = '''    g_cfg.document_width = record.docWidth > 0 ? record.docWidth : g_cfg.default_document_width;
    {
        FILE* f = _fsopen("C:\\\\Users\\\\MoYi-Sheep\\\\Desktop\\\\debug_log.txt", "a", _SH_DENYNO);
        if (f) {
            SYSTEMTIME st; GetLocalTime(&st);
            fprintf(f, "[%02d:%02d:%02d.%03d] [on_book_parsed] g_cfg.document_width=%.1f, default=%.1f\\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, g_cfg.document_width, g_cfg.default_document_width);
            fclose(f);
        }
    }'''

new = '''    g_cfg.document_width = record.docWidth > 0 ? record.docWidth : g_cfg.default_document_width;
    {
        FILE* f = _fsopen("C:\\\\Users\\\\MoYi-Sheep\\\\Desktop\\\\debug_log.txt", "a", _SH_DENYNO);
        if (f) {
            SYSTEMTIME st; GetLocalTime(&st);
            fprintf(f, "[%02d:%02d:%02d.%03d] [on_book_parsed] g_cfg.document_width=%d, default=%d\\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, g_cfg.document_width, g_cfg.default_document_width);
            fclose(f);
        }
    }'''

if old in content:
    content = content.replace(old, new)
    with open('SimpleReader/RenderHost.cpp', 'w', encoding='utf-8') as f:
        f.write(content)
    print('Done')
else:
    print('Pattern not found')