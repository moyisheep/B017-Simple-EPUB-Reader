#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""跨行字符串字面量检查（纯标准库）。

用途：C/C++ 里 `"...\\n"` 若被误写成真实换行，编译器只会给 `C2001 常量中有换行符`，
而这类错误一旦混进集成批次就要多耗一轮构建。这个脚本用一个小状态机把注释、字符
常量、字符串字面量区分开，只报「行末仍停在字符串字面量里」的行——正是 C2001。

用法：
  python src/Tests/check_string_literals.py            # 扫 src/ 与 tests/
  python src/Tests/check_string_literals.py <path>...  # 扫指定文件/目录

退出码：0 = 干净，1 = 有问题，2 = 参数/IO 错误。
"""

import os
import sys

CODE, LINE_COMMENT, BLOCK_COMMENT, STRING, CHAR, RAW_STRING = range(6)


def scan(text):
    """返回 [(行号, 该行文本)]，即字面量在行末仍未闭合的位置。"""
    problems = []
    state = CODE
    line = 1
    line_start = 0
    i = 0
    n = len(text)
    escape = False
    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ''
        if ch == '\n':
            if state in (STRING, CHAR):
                problems.append((line, text[line_start:i]))
                state = CODE
            elif state == LINE_COMMENT:
                state = CODE
            line += 1
            line_start = i + 1
            escape = False
            i += 1
            continue
        if state == CODE:
            if ch == '/' and nxt == '/':
                state = LINE_COMMENT
                i += 2
                continue
            if ch == '/' and nxt == '*':
                state = BLOCK_COMMENT
                i += 2
                continue
            if ch == 'R' and nxt == '"':
                # 原始字符串 R"delim( ... )delim"：整段跳过，不参与跨行判断。
                open_paren = text.find('(', i + 2)
                if open_paren < 0:
                    problems.append((line, text[line_start:i]))
                    return problems
                delim = text[i + 2:open_paren]
                terminator = ')' + delim + '"'
                end = text.find(terminator, open_paren + 1)
                if end < 0:
                    problems.append((line, text[line_start:i]))
                    return problems
                consumed = text[i:end + len(terminator)]
                line += consumed.count('\n')
                i = end + len(terminator)
                line_start = text.rfind('\n', 0, i) + 1
                continue
            if ch == '"':
                state = STRING
                escape = False
                i += 1
                continue
            if ch == "'":
                # C++14 数字分隔符（86'400 / 0xFF'FF）不是字符常量，但要与宽字符
                # 前缀（L'0' / U'甲'）区分：只有前一个字符是数字、或再前一个也是
                # 十六进制数字时才当作分隔符。
                prev = text[i - 1] if i > 0 else ''
                prev2 = text[i - 2] if i > 1 else ''
                hex_digits = '0123456789abcdefABCDEF'
                if (prev in hex_digits and nxt in hex_digits
                        and (prev.isdigit() or prev2 in hex_digits)):
                    i += 1
                    continue
                state = CHAR
                escape = False
                i += 1
                continue
            i += 1
            continue
        if state == BLOCK_COMMENT:
            if ch == '*' and nxt == '/':
                state = CODE
                i += 2
                continue
            i += 1
            continue
        if state == LINE_COMMENT:
            i += 1
            continue
        # STRING / CHAR
        if escape:
            escape = False
            i += 1
            continue
        if ch == '\\':
            escape = True
            i += 1
            continue
        if (state == STRING and ch == '"') or (state == CHAR and ch == "'"):
            state = CODE
        i += 1
    return problems


def iter_sources(root):
    for base, _dirs, files in os.walk(root):
        for name in files:
            if name.endswith(('.cpp', '.cc', '.c', '.h', '.hpp')):
                yield os.path.join(base, name)


def main(argv):
    targets = argv[1:] or [os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'src'),
                           os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'tests')]
    files = []
    for target in targets:
        if os.path.isdir(target):
            files.extend(iter_sources(target))
        elif os.path.isfile(target):
            files.append(target)
        else:
            sys.stderr.write('ERROR: 路径不存在: ' + target + chr(10))
            return 2
    total = 0
    for path in files:
        try:
            text = open(path, encoding='utf-8', errors='replace').read()
        except OSError as exc:
            sys.stderr.write('ERROR: 读不到 %s: %s%s' % (path, exc, chr(10)))
            return 2
        for line_no, line_text in scan(text):
            sys.stderr.write('%s:%d: 字符串/字符字面量跨行（C2001）：%s%s'
                             % (path, line_no, line_text.strip()[:100], chr(10)))
            total += 1
    if total:
        sys.stderr.write('共 %d 处跨行字面量%s' % (total, chr(10)))
        return 1
    print('check_string_literals: OK（%d 个文件，无跨行字面量）' % len(files))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
