import re

with open('SimpleReader/RenderHost.cpp', 'r', encoding='utf-8') as f:
    content = f.read()

old = '''    g_vd->load_book();
    g_vd->load_html(g_book->get_spine()[spine_id].href);

    UpdateCache();          // 复用前面给出的 UpdateCache()


    PostMessage(g_hWnd, WM_SIZE, 0, 0);'''

new = '''    g_vd->load_book();
    g_vd->load_html(g_book->get_spine()[spine_id].href);

    OutputDebugStringA("[on_book_parsed] first chapter queued\\n");

    UpdateCache();          // 复用前面给出的 UpdateCache()


    PostMessage(g_hWnd, WM_SIZE, 0, 0);'''

if old in content:
    content = content.replace(old, new)
    with open('SimpleReader/RenderHost.cpp', 'w', encoding='utf-8') as f:
        f.write(content)
    print('Done')
else:
    print('Pattern not found')