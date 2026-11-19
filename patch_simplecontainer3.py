import re

with open('SimpleReader/SimpleContainer.cpp', 'r', encoding='utf-8') as f:
    content = f.read()

old = '''void SimpleContainer::present(float x, float y, litehtml::position* clip)
{
    OutputDebugStringA("[SimpleContainer::present] called\\n");
    std::unique_ptr<Timer> timer = std::make_unique<Timer>("【绘制耗时】");'''

new = '''static void log_to_file(const char* msg) {
    FILE* f = _fsopen("C:\\\\Users\\\\MoYi-Sheep\\\\Desktop\\\\debug_log.txt", "a", _SH_DENYNO);
    if (f) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        fprintf(f, "[%02d:%02d:%02d.%03d] %s\\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, msg);
        fclose(f);
    }
}

void SimpleContainer::present(float x, float y, litehtml::position* clip)
{
    log_to_file("[SimpleContainer::present] called");
    std::unique_ptr<Timer> timer = std::make_unique<Timer>("【绘制耗时】");'''

if old in content:
    content = content.replace(old, new)
    with open('SimpleReader/SimpleContainer.cpp', 'w', encoding='utf-8') as f:
        f.write(content)
    print('Done')
else:
    print('Pattern not found')