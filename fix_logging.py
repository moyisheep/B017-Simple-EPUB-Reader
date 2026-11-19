with open('SimpleReader/SimpleContainer.cpp', 'r', encoding='utf-8') as f:
    content = f.read()

old = '''    {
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
    }'''

new = '''    {
        FILE* f = _fsopen("C:\\\\Users\\\\MoYi-Sheep\\\\Desktop\\\\debug_log.txt", "a", _SH_DENYNO);
        if (f) {
            SYSTEMTIME st; GetLocalTime(&st);
            if (clip) {
                fprintf(f, "[%02d:%02d:%02d.%03d] [SimpleContainer::present] x=%.1f y=%.1f clip: l=%.1f t=%.1f r=%.1f b=%.1f w=%.1f h=%.1f zoom=%.3f\\n",
                    st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
                    x, y,
                    static_cast<double>(clip->left()), static_cast<double>(clip->top()),
                    static_cast<double>(clip->right()), static_cast<double>(clip->bottom()),
                    static_cast<double>(clip->width()), static_cast<double>(clip->height()),
                    m_zoom_factor);
            } else {
                fprintf(f, "[%02d:%02d:%02d.%03d] [SimpleContainer::present] x=%.1f y=%.1f clip=NULL zoom=%.3f\\n",
                    st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, x, y, m_zoom_factor);
            }
            fclose(f);
        }
    }'''

if old in content:
    content = content.replace(old, new)
    with open('SimpleReader/SimpleContainer.cpp', 'w', encoding='utf-8', newline='') as f:
        f.write(content)
    print('Done')
else:
    print('Pattern not found')