with open('SimpleReader/SimpleContainer.cpp', 'r', encoding='utf-8') as f:
    content = f.read()

old = '''    {
        FILE* f = _fsopen("C:\\\\Users\\\\MoYi-Sheep\\\\Desktop\\\\debug_log.txt", "a", _SH_DENYNO);
        if (f) {
            SYSTEMTIME st; GetLocalTime(&st);
            if (clip) {
                double cl = static_cast<double>(clip->left());
                double ct = static_cast<double>(clip->top());
                double cr = static_cast<double>(clip->right());
                double cb = static_cast<double>(clip->bottom());
                double cw = static_cast<double>(clip->width());
                double ch = static_cast<double>(clip->height());
                fprintf(f, "[%02d:%02d:%02d.%03d] [SimpleContainer::present] x=%.1f y=%.1f clip: l=%.1f t=%.1f r=%.1f b=%.1f w=%.1f h=%.1f zoom=%.3f\\n",
                    st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
                    x, y,
                    cl, ct, cr, cb, cw, ch, m_zoom_factor);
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
                // Use member variables directly to avoid potential macro conflicts with left/right
                double cl = static_cast<double>(clip->x);
                double ct = static_cast<double>(clip->y);
                double cw = static_cast<double>(clip->width);
                double ch = static_cast<double>(clip->height);
                double cr = cl + cw;
                double cb = ct + ch;
                fprintf(f, "[%02d:%02d:%02d.%03d] [SimpleContainer::present] x=%.1f y=%.1f clip: l=%.1f t=%.1f r=%.1f b=%.1f w=%.1f h=%.1f zoom=%.3f\\n",
                    st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
                    x, y,
                    cl, ct, cr, cb, cw, ch, m_zoom_factor);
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