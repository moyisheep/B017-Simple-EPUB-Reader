import re

with open('SimpleReader/ViewWindow.cpp', 'r', encoding='utf-8') as f:
    content = f.read()

old = '''#include "ViewWindow.h"

#include <algorithm>

#include "SimpleContainer.h"'''

new = '''#include "ViewWindow.h"

#include <algorithm>
#include <cstdio>
#include <share.h>

#include "SimpleContainer.h"'''

if old in content:
    content = content.replace(old, new)
    with open('SimpleReader/ViewWindow.cpp', 'w', encoding='utf-8') as f:
        f.write(content)
    print('Done')
else:
    print('Pattern not found')