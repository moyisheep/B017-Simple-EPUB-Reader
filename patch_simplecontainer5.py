import re

with open('SimpleReader/SimpleContainer.cpp', 'r', encoding='utf-8') as f:
    content = f.read()

old = '''    OutputDebugStringA("[SimpleContainer] D2D device context and swap chain ready\\n");'''

new = '''    {
        FILE* f = _fsopen("C:\\\\Users\\\\MoYi-Sheep\\\\Desktop\\\\debug_log.txt", "a", _SH_DENYNO);
        if (f) {
            SYSTEMTIME st; GetLocalTime(&st);
            fprintf(f, "[%02d:%02d:%02d.%03d] [SimpleContainer] D2D device context and swap chain ready\\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
            fclose(f);
        }
    }'''

if old in content:
    content = content.replace(old, new)
    with open('SimpleReader/SimpleContainer.cpp', 'w', encoding='utf-8') as f:
        f.write(content)
    print('Done')
else:
    print('Pattern not found')