import re

with open('SimpleReader/RenderHost.cpp', 'r', encoding='utf-8') as f:
    content = f.read()

old = '''void on_cache_updated(LPARAM lp)
{
    OutputDebugStringA("[on_cache_updated] called\\n");
    if (!g_vd || !g_cMain) return;'''

new = '''void on_cache_updated(LPARAM lp)
{
    {
        FILE* f = _fsopen("C:\\\\Users\\\\MoYi-Sheep\\\\Desktop\\\\debug_log.txt", "a", _SH_DENYNO);
        if (f) {
            SYSTEMTIME st; GetLocalTime(&st);
            fprintf(f, "[%02d:%02d:%02d.%03d] [on_cache_updated] called\\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
            fclose(f);
        }
    }
    if (!g_vd || !g_cMain) return;'''

if old in content:
    content = content.replace(old, new)
    with open('SimpleReader/RenderHost.cpp', 'w', encoding='utf-8') as f:
        f.write(content)
    print('Done')
else:
    print('Pattern not found')