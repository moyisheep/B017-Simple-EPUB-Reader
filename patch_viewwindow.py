import re

with open('SimpleReader/ViewWindow.cpp', 'r', encoding='utf-8') as f:
    content = f.read()

old = '''        if (g_cMain && g_cMain->has_doc())
        {
            g_frame_count += 1;
            //OutputDebugStringA("[View] WM_PAINT\\n");
            //RECT rc;
            //GetClientRect(g_hView, &rc);
            int x = g_center_offset;
            int y = -g_offsetY.load(std::memory_order_relaxed);
            //float w = g_cfg.document_width;
            //float h = rc.bottom - rc.top;
            //litehtml::position clip(x, 0, w, h / g_cMain->m_zoom_factor);

            RECT r = ps.rcPaint;
            litehtml::position clip{ (float)r.left, (float)r.top, (float)(r.right - r.left), (float)(r.bottom - r.top) };
            g_cMain->present(x, y, &clip);'''

new = '''        if (g_cMain && g_cMain->has_doc())
        {
            g_frame_count += 1;
            int x = g_center_offset;
            int y = -g_offsetY.load(std::memory_order_relaxed);
            float zoom = g_cMain->m_zoom_factor;

            RECT r = ps.rcPaint;
            // Convert device pixel clip rect to document coordinates (pre-zoom)
            // The render target has Scale(zoom_factor) transform, so 1 doc unit = zoom device pixels
            litehtml::position clip{ 
                (float)r.left / zoom, 
                (float)r.top / zoom, 
                (float)(r.right - r.left) / zoom, 
                (float)(r.bottom - r.top) / zoom 
            };
            g_cMain->present(x, y, &clip);'''

if old in content:
    content = content.replace(old, new)
    with open('SimpleReader/ViewWindow.cpp', 'w', encoding='utf-8') as f:
        f.write(content)
    print('Done')
else:
    print('Pattern not found')