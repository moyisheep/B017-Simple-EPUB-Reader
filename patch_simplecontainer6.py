import re

with open('SimpleReader/SimpleContainer.cpp', 'r', encoding='utf-8') as f:
    content = f.read()

old = '''#include "SimpleContainer.h"
#include <wincodec.h>
#include <d2d1_3.h>
#include <d3d11.h>
#include <gdiplus.h>
#include <fstream>
#pragma comment(lib, "gdiplus.lib")
#include <algorithm>'''

new = '''#include "SimpleContainer.h"
#include <wincodec.h>
#include <d2d1_3.h>
#include <d3d11.h>
#include <gdiplus.h>
#include <fstream>
#include <cstdio>
#include <share.h>
#pragma comment(lib, "gdiplus.lib")
#include <algorithm>'''

if old in content:
    content = content.replace(old, new)
    with open('SimpleReader/SimpleContainer.cpp', 'w', encoding='utf-8') as f:
        f.write(content)
    print('Done')
else:
    print('Pattern not found')