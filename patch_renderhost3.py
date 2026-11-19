import re

with open('SimpleReader/RenderHost.cpp', 'r', encoding='utf-8') as f:
    content = f.read()

old = '''    g_vd->load_book();
    g_vd->load_html(g_book->get_spine()[spine_id].href);

    OutputDebugStringA("[on_book_parsed] first chapter queued\\n");

    UpdateCache();'''

new = '''    g_vd->load_book();
    g_vd->load_html(g_book->get_spine()[spine_id].href);

    {
        FILE* f = _fsopen("C:\\\\Users\\\\MoYi-Sheep\\\\Desktop\\\\debug_log.txt", "a", _SH_DENYNO);
        if (f) {
            SYSTEMTIME st; GetLocalTime(&st);
            fprintf(f, "[%02d:%02d:%02d.%03d] [on_book_parsed] first chapter queued\\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
            fclose(f);
        }
    }

    UpdateCache();'''

if old in content:
    content = content.replace(old, new)
    with open('SimpleReader/RenderHost.cpp', 'w', encoding='utf-8') as f:
        f.write(content)
    print('Done')
else:
    print('Pattern not found')