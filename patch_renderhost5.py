import re

with open('SimpleReader/RenderHost.cpp', 'r', encoding='utf-8') as f:
    content = f.read()

old = '''#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <vector>'''

new = '''#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <vector>
#include <cstdio>
#include <share.h>'''

if old in content:
    content = content.replace(old, new)
    with open('SimpleReader/RenderHost.cpp', 'w', encoding='utf-8') as f:
        f.write(content)
    print('Done')
else:
    print('Pattern not found')