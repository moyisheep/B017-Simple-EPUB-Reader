import re

with open('SimpleReader/RenderHost.cpp', 'r', encoding='utf-8') as f:
    content = f.read()

old = '''void on_cache_updated(LPARAM lp)
{
    if (!g_vd || !g_cMain) return;   // 宿主已销毁时的收尾竞态防护

    if (g_vd->m_isReloading.exchange(false)) {'''

new = '''void on_cache_updated(LPARAM lp)
{
    OutputDebugStringA("[on_cache_updated] called\\n");
    if (!g_vd || !g_cMain) return;   // 宿主已销毁时的收尾竞态防护

    if (g_vd->m_isReloading.exchange(false)) {'''

if old in content:
    content = content.replace(old, new)
    with open('SimpleReader/RenderHost.cpp', 'w', encoding='utf-8') as f:
        f.write(content)
    print('Done')
else:
    print('Pattern not found')