import re

with open('SimpleReader/SimpleContainer.cpp', 'r', encoding='utf-8') as f:
    content = f.read()

old = '''    /* 1) D2D 工厂（1.1 ） */
    HRESULT hr = D2D1CreateFactory(
        D2D1_FACTORY_TYPE_SINGLE_THREADED,
        __uuidof(ID2D1Factory1),
        nullptr,
        reinterpret_cast<void**>(m_d2dFactory.GetAddressOf()));
    if (FAILED(hr)) {
        OutputDebugStringA("D2D1CreateFactory failed\\n");
        return;
    }'''

new = '''    /* 1) D2D 工厂（1.1 ） */
    HRESULT hr = D2D1CreateFactory(
        D2D1_FACTORY_TYPE_SINGLE_THREADED,
        __uuidof(ID2D1Factory1),
        nullptr,
        reinterpret_cast<void**>(m_d2dFactory.GetAddressOf()));
    if (FAILED(hr)) {
        OutputDebugStringA("D2D1CreateFactory failed\\n");
        return;
    }
    OutputDebugStringA("[SimpleContainer] D2D factory created\\n");'''

if old in content:
    content = content.replace(old, new)
    with open('SimpleReader/SimpleContainer.cpp', 'w', encoding='utf-8') as f:
        f.write(content)
    print('Done')
else:
    print('Pattern not found')