import re

with open('SimpleReader/SimpleContainer.cpp', 'r', encoding='utf-8') as f:
    content = f.read()

old = '''void SimpleContainer::present(float x, float y, litehtml::position* clip)
{
    log_to_file("[SimpleContainer::present] called");
    std::unique_ptr<Timer> timer = std::make_unique<Timer>("【绘制耗时】");

    m_lines.clear();'''

new = '''void SimpleContainer::present(float x, float y, litehtml::position* clip)
{
    {
        FILE* f = _fsopen("C:\\\\Users\\\\MoYi-Sheep\\\\Desktop\\\\debug_log.txt", "a", _SH_DENYNO);
        if (f) {
            SYSTEMTIME st; GetLocalTime(&st);
            if (clip) {
                fprintf(f, "[%02d:%02d:%02d.%03d] [SimpleContainer::present] x=%.1f y=%.1f clip: l=%.1f t=%.1f r=%.1f b=%.1f w=%.1f h=%.1f zoom=%.3f\\n",
                    st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
                    x, y,
                    clip->left(), clip->top(), clip->right(), clip->bottom(),
                    clip->width(), clip->height(), m_zoom_factor);
            } else {
                fprintf(f, "[%02d:%02d:%02d.%03d] [SimpleContainer::present] x=%.1f y=%.1f clip=NULL zoom=%.3f\\n",
                    st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, x, y, m_zoom_factor);
            }
            fclose(f);
        }
    }
    log_to_file("[SimpleContainer::present] called");
    std::unique_ptr<Timer> timer = std::make_unique<Timer>("【绘制耗时】");

    m_lines.clear();'''

# Handle CRLF
old_crlf = old.replace('\n', '\r\n')
new_crlf = new.replace('\n', '\r\n')

if old_crlf in content:
    content = content.replace(old_crlf, new_crlf)
    with open('SimpleReader/SimpleContainer.cpp', 'w', encoding='utf-8', newline='') as f:
        f.write(content)
    print('Done')
else:
    print('Pattern not found even with CRLF')
    # Debug: show what we have around line 311
    idx = content.find('void SimpleContainer::present')
    if idx >= 0:
        print('Found at index:', idx)
        print('Context:', repr(content[idx:idx+200]))