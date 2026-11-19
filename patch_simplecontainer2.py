import re

with open('SimpleReader/SimpleContainer.cpp', 'r', encoding='utf-8') as f:
    content = f.read()

old = '''    m_dc->SetTarget(m_targetBmp.Get());

    m_dc->SetDpi(m_dpi_x, m_dpi_y);'''

new = '''    m_dc->SetTarget(m_targetBmp.Get());

    m_dc->SetDpi(m_dpi_x, m_dpi_y);
    OutputDebugStringA("[SimpleContainer] D2D device context and swap chain ready\\n");'''

if old in content:
    content = content.replace(old, new)
    with open('SimpleReader/SimpleContainer.cpp', 'w', encoding='utf-8') as f:
        f.write(content)
    print('Done')
else:
    print('Pattern not found')