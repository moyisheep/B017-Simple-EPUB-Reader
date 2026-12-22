#!/usr/bin/env python3
"""hostcontract_symbols.py —— 拆分 HostContract.cpp 的「符号清单基线」工具。

拆分类重构最容易出的错不是编译，而是**悄悄少搬一个函数**（编译过了，因为没人调用它）
或**多搬一份副本**（两个定义，链接期才炸，或行为分叉）。本工具把「拆分前有哪些顶层
函数、各自被调用多少次」固化成清单，拆分后 `--check` 必须**零差异**。

用法：
    python src/Tests/hostcontract_symbols.py --emit src/Tests/hostcontract_baseline.txt
    python src/Tests/hostcontract_symbols.py --check src/Tests/hostcontract_baseline.txt

口径：
  * 函数定义：`src/App/HostContract*.cpp` 里列 0 起的 `ret name(...)` 或 `static ret name(...)`；
  * 调用数：`src/` 下所有 `.cpp/.h` 里出现 `name(` 的次数（含定义行本身，所以它同时能发现
    「定义被搬走但调用点没跟上」与「重复定义」——数量变化就是差异）；
  * 只做文本统计，不做 C++ 语义分析。它守的是「搬移前后同一份事实」，不是替代编译。
"""
from __future__ import annotations

import argparse
import glob
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
DEF_DIRS = [os.path.join(ROOT, "src", "App")]
SRC_DIRS = [os.path.join(ROOT, "src")]

# 列 0 起的函数定义（含返回类型所在行）；排除 if/for/while/switch/namespace 等关键字行。
DEF_RE = re.compile(
    r"^(?:static\s+)?(?:inline\s+)?"
    r"(?:void|bool|int|float|double|long|std::[A-Za-z_:<>,\s]+|[A-Za-z_][A-Za-z0-9_:<>]*\s*\*)"
    r"[\s&*]+([A-Za-z_][A-Za-z0-9_]*)\s*\(",
)
SKIP_NAMES = {"if", "for", "while", "switch", "catch", "return", "sizeof"}


def host_contract_files():
    """扫 src/App 下**所有** .cpp 的定义。
    拆分类重构会把定义搬到新文件（如 HostInput.cpp），只扫 HostContract*.cpp 会把
    「搬走」误报成 MISSING；扫全集才能表达「这个符号仍然恰好定义一次」。"""
    out = []
    for d in DEF_DIRS:
        out.extend(sorted(glob.glob(os.path.join(d, "*.cpp"))))
    return out


def read(p):
    try:
        with open(p, "r", encoding="utf-8", errors="replace") as f:
            return f.read().split("\n")
    except OSError:
        return []


def definitions():
    """返回 {函数名: 定义次数}（只统计 HostContract*.cpp）。"""
    defs = {}
    for p in host_contract_files():
        src_lines = read(p)
        for idx, line in enumerate(src_lines):
            if not line or line[0].isspace():
                continue
            if line.rstrip().endswith(";"):     # 原型声明不算定义
                continue
            m = DEF_RE.match(line)
            if not m:
                continue
            name = m.group(1)
            if name in SKIP_NAMES:
                continue
            defs[name] = defs.get(name, 0) + 1
    return defs


def call_counts(names):
    counts = {n: 0 for n in names}
    pattern = re.compile(r"\b(" + "|".join(re.escape(n) for n in names) + r")\s*\(")
    for d in SRC_DIRS:
        for path in glob.glob(os.path.join(d, "**", "*.*"), recursive=True):
            if not path.endswith((".cpp", ".h", ".hpp")):
                continue
            for line in read(path):
                if line[:1] and not line[0].isspace() and line.rstrip().endswith(";") and DEF_RE.match(line):
                    continue                    # 头文件/源文件里的声明行不算调用
                for m in pattern.finditer(line):
                    counts[m.group(1)] = counts.get(m.group(1), 0) + 1
    return counts


def snapshot():
    defs = definitions()
    counts = call_counts(list(defs.keys()))
    return {n: (defs[n], counts.get(n, 0)) for n in sorted(defs)}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--emit", metavar="PATH", help="写基线清单")
    ap.add_argument("--check", metavar="PATH", help="与基线清单比对，零差异才返回 0")
    a = ap.parse_args()
    if not a.emit and not a.check:
        ap.error("需要 --emit 或 --check")

    cur = snapshot()
    if a.emit:
        with open(a.emit, "w", encoding="utf-8") as f:
            f.write("# HostContract 符号基线：symbol\\tdefs\\tcalls\n")
            f.write("# 由 src/Tests/hostcontract_symbols.py --emit 生成；拆分类重构必须零差异。\n")
            for n, (d, c) in cur.items():
                f.write("%s\t%d\t%d\n" % (n, d, c))
        print("SYMBOLS emit %d symbols -> %s" % (len(cur), a.emit))
        return 0

    base = {}
    for line in read(a.check):
        if not line or line.startswith("#"):
            continue
        parts = line.split("\t")
        if len(parts) == 3:
            base[parts[0]] = (int(parts[1]), int(parts[2]))
    missing = sorted(set(base) - set(cur))
    added = sorted(set(cur) - set(base))
    changed = sorted(n for n in set(base) & set(cur) if base[n] != cur[n])
    for n in missing:
        print("SYMBOLS-MISSING %s (base defs=%d calls=%d)" % (n, base[n][0], base[n][1]))
    for n in added:
        print("SYMBOLS-ADDED %s (now defs=%d calls=%d)" % (n, cur[n][0], cur[n][1]))
    for n in changed:
        print("SYMBOLS-CHANGED %s base=%s now=%s" % (n, base[n], cur[n]))
    problems = len(missing) + len(added) + len(changed)
    print("SYMBOLS check base=%d now=%d problems=%d" % (len(base), len(cur), problems))
    print("VERDICT=%s" % ("OK" if problems == 0 else "DIFF"))
    return 0 if problems == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
