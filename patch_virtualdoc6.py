import re

with open('SimpleReader/VirtualDoc.cpp', 'r', encoding='utf-8') as f:
    content = f.read()

old = '''#include "Lang.h"
#include "VirtualDoc.h"

#include <string>
#include <chrono>

#include "SimpleContainer.h"'''

new = '''#include "Lang.h"
#include "VirtualDoc.h"

#include <string>
#include <chrono>
#include <cstdio>
#include <share.h>

#include "SimpleContainer.h"'''

if old in content:
    content = content.replace(old, new)
    with open('SimpleReader/VirtualDoc.cpp', 'w', encoding='utf-8') as f:
        f.write(content)
    print('Done')
else:
    print('Pattern not found')