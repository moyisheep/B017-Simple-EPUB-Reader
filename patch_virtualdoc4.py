import re

with open('SimpleReader/VirtualDoc.cpp', 'r', encoding='utf-8') as f:
    content = f.read()

old = '''        OutputDebugStringA("[workerLoop] doc created, height=");
        char dbgbuf[64];
        float doc_h = doc ? static_cast<float>(doc->height()) : 0.0f;
        sprintf_s(dbgbuf, "%.1f", doc_h);
        OutputDebugStringA(dbgbuf);
        OutputDebugStringA("\\n");'''

new = '''        {
            FILE* f = _fsopen("C:\\\\Users\\\\MoYi-Sheep\\\\Desktop\\\\debug_log.txt", "a", _SH_DENYNO);
            if (f) {
                SYSTEMTIME st; GetLocalTime(&st);
                float doc_h = doc ? static_cast<float>(doc->height()) : 0.0f;
                fprintf(f, "[%02d:%02d:%02d.%03d] [workerLoop] doc created, height=%.1f\\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, doc_h);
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