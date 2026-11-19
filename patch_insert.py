with open('SimpleReader/SimpleContainer.cpp', 'r', encoding='utf-8') as f:
    lines = f.readlines()

insert_lines = [
    '    {\n',
    '        FILE* f = _fsopen("C:\\\\Users\\\\MoYi-Sheep\\\\Desktop\\\\debug_log.txt", "a", _SH_DENYNO);\n',
    '        if (f) {\n',
    '            SYSTEMTIME st; GetLocalTime(&st);\n',
    '            if (clip) {\n',
    '                fprintf(f, "[%02d:%02d:%02d.%03d] [SimpleContainer::present] x=%.1f y=%.1f clip: l=%.1f t=%.1f r=%.1f b=%.1f w=%.1f h=%.1f zoom=%.3f\\n",\n',
    '                    st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,\n',
    '                    x, y,\n',
    '                    clip->left(), clip->top(), clip->right(), clip->bottom(),\n',
    '                    clip->width(), clip->height(), m_zoom_factor);\n',
    '            } else {\n',
    '                fprintf(f, "[%02d:%02d:%02d.%03d] [SimpleContainer::present] x=%.1f y=%.1f clip=NULL zoom=%.3f\\n",\n',
    '                    st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, x, y, m_zoom_factor);\n',
    '            }\n',
    '            fclose(f);\n',
    '        }\n',
    '    }\n',
]

new_lines = lines[:312] + insert_lines + lines[312:]

with open('SimpleReader/SimpleContainer.cpp', 'w', encoding='utf-8', newline='') as f:
    f.writelines(new_lines)
print('Done')