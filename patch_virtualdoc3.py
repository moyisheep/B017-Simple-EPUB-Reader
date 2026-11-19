import re

with open('SimpleReader/VirtualDoc.cpp', 'r', encoding='utf-8') as f:
    content = f.read()

old = '''        OutputDebugStringA("[workerLoop] doc created, height=");
        char dbgbuf[64];
        float h = doc ? static_cast<float>(doc->height()) : 0.0f;
        sprintf_s(dbgbuf, "%.1f", h);
        OutputDebugStringA(dbgbuf);
        OutputDebugStringA("\\n");'''

new = '''        OutputDebugStringA("[workerLoop] doc created, height=");
        char dbgbuf[64];
        float doc_h = doc ? static_cast<float>(doc->height()) : 0.0f;
        sprintf_s(dbgbuf, "%.1f", doc_h);
        OutputDebugStringA(dbgbuf);
        OutputDebugStringA("\\n");'''

if old in content:
    content = content.replace(old, new)
    with open('SimpleReader/VirtualDoc.cpp', 'w', encoding='utf-8') as f:
        f.write(content)
    print('Done')
else:
    print('Pattern not found')