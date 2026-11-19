import re

with open('SimpleReader/VirtualDoc.cpp', 'r', encoding='utf-8') as f:
    content = f.read()

old = '''        auto doc = litehtml::document::createFromString(
            { html.c_str(), litehtml::encoding::utf_8 }, m_container.get(), litehtml::master_css, css);

        timer.reset();
        TimerOutput::Instance().print();
        timer = std::make_unique<Timer>("【渲染耗时】");

        doc->render(g_cfg.page_mode ? g_cfg.page_content_w() : g_cfg.document_width);'''

new = '''        auto doc = litehtml::document::createFromString(
            { html.c_str(), litehtml::encoding::utf_8 }, m_container.get(), litehtml::master_css, css);

        OutputDebugStringA("[workerLoop] doc created, height=");
        char dbgbuf[64];
        sprintf_s(dbgbuf, "%.1f", doc ? doc->height() : 0.0f);
        OutputDebugStringA(dbgbuf);
        OutputDebugStringA("\\n");

        timer.reset();
        TimerOutput::Instance().print();
        timer = std::make_unique<Timer>("【渲染耗时】");

        doc->render(g_cfg.page_mode ? g_cfg.page_content_w() : g_cfg.document_width);

        OutputDebugStringA("[workerLoop] doc rendered\\n");'''

if old in content:
    content = content.replace(old, new)
    with open('SimpleReader/VirtualDoc.cpp', 'w', encoding='utf-8') as f:
        f.write(content)
    print('Done')
else:
    print('Pattern not found')
    # Try to find the pattern with regex
    import re
    pattern = re.compile(r'auto doc = litehtml::document::createFromString.*?doc->render\(g_cfg\.page_mode \? g_cfg\.page_content_w\(\) : g_cfg\.document_width\)\);', re.DOTALL)
    matches = pattern.findall(content)
    print(f'Found {len(matches)} matches with regex')
    if matches:
        print('First match:', repr(matches[0][:200]))