import re

with open('SimpleReader/VirtualDoc.cpp', 'r', encoding='utf-8') as f:
    content = f.read()

old = '''        {
            FILE* f = _fsopen("C:\\\\Users\\\\MoYi-Sheep\\\\Desktop\\\\debug_log.txt", "a", _SH_DENYNO);
            if (f) {
                SYSTEMTIME st; GetLocalTime(&st);
                if (doc) {
                    fprintf(f, "[%02d:%02d:%02d.%03d] [workerLoop] doc created, height=%.1f, root=%p\\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, static_cast<float>(doc->height()), doc->root().get());
                    if (doc->root()) {
                        fprintf(f, "[%02d:%02d:%02d.%03d] [workerLoop] root element count=%zu\\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, doc->root()->get_children_count());
                    }
                } else {
                    fprintf(f, "[%02d:%02d:%02d.%03d] [workerLoop] doc created FAILED (nullptr)\\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
                }
                fclose(f);
            }
        }'''

new = '''        {
            FILE* f = _fsopen("C:\\\\Users\\\\MoYi-Sheep\\\\Desktop\\\\debug_log.txt", "a", _SH_DENYNO);
            if (f) {
                SYSTEMTIME st; GetLocalTime(&st);
                if (doc) {
                    fprintf(f, "[%02d:%02d:%02d.%03d] [workerLoop] doc created, height=%.1f, root=%p\\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, static_cast<float>(doc->height()), doc->root().get());
                    if (doc->root()) {
                        fprintf(f, "[%02d:%02d:%02d.%03d] [workerLoop] root element count=%zu\\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, doc->root()->children().size());
                    }
                } else {
                    fprintf(f, "[%02d:%02d:%02d.%03d] [workerLoop] doc created FAILED (nullptr)\\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
                }
                fclose(f);
            }
        }'''

if old in content:
    content = content.replace(old, new)
    with open('SimpleReader/VirtualDoc.cpp', 'w', encoding='utf-8') as f:
        f.write(content)
    print('Done')
else:
    print('Pattern not found')