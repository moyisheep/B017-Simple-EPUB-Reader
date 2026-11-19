import re

with open('SimpleReader/VirtualDoc.cpp', 'r', encoding='utf-8') as f:
    content = f.read()

old = '''        OutputDebugStringA("[workerLoop] doc rendered\\n");'''

new = '''        {
            FILE* f = _fsopen("C:\\\\Users\\\\MoYi-Sheep\\\\Desktop\\\\debug_log.txt", "a", _SH_DENYNO);
            if (f) {
                SYSTEMTIME st; GetLocalTime(&st);
                fprintf(f, "[%02d:%02d:%02d.%03d] [workerLoop] doc rendered\\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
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