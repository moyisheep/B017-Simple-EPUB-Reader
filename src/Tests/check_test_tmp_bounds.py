#!/usr/bin/env python3
"""测试临时产物硬边界守护：tests/ 下不得使用系统临时目录。

背景：2026-12-21 审计发现 tests/ 里 25 个文件在读/写系统临时目录
（SystemTempDir / GetTempPath / TMPDIR / %TEMP%），两条 parser 用例一轮 ctest
在 %TEMP% 顶层留下 14 504 + 98 个条目（24.3 MB 小文件）——既是硬边界违规
（工作区外写文件），也是测量时的 IO 噪声源。

口径：测试产物一律落 <工作区>/.build/_testtmp/<用例>/，由 tests/unit/TempDir.h
提供唯一入口（sr_test::temp_root / sr_test::cleanup_temp）。本脚本把
"下次谁再写回系统临时目录"变成机器抓：命中即失败。

用法：
    python src/Tests/check_test_tmp_bounds.py [--root <repo>]

退出码：0 = 干净；1 = 有命中（逐条打印 文件:行: 内容）。
"""
import os
import re
import sys

# 允许出现这些字符串的唯一文件（临时根目录的解析点本身）。
ALLOWED_FILES = {
    os.path.join("tests", "unit", "TempDir.h"),
}

PATTERNS = [
    ("SystemTempDir", re.compile(r"temp_directory_path\s*\(")),
    ("GetTempPath", re.compile(r"\bGetTempPath[AW]?\s*\(")),
    ("TMPDIR", re.compile(r"\bTMPDIR\b")),
    ("env-TEMP", re.compile(r"%(?:TEMP|TMP)%")),
    ("env-TEMP", re.compile(r"\b(?:getenv|GetEnvironmentVariable[AW]?)\s*\(\s*(?:\"|L\")TEMP(?:\"|L\")")),
]

TEXT_EXT = {".h", ".hpp", ".cpp", ".cc", ".c", ".cxx", ".py", ".cmake", ".txt", ".md"}


def scan(root):
    tests_dir = os.path.join(root, "tests")
    hits = []
    scanned = 0
    for dirpath, dirnames, filenames in os.walk(tests_dir):
        dirnames[:] = [d for d in dirnames if d not in {"__pycache__", ".git"}]
        for name in filenames:
            ext = os.path.splitext(name)[1].lower()
            if ext not in TEXT_EXT:
                continue
            full = os.path.join(dirpath, name)
            rel = os.path.relpath(full, root)
            if rel.replace("/", os.sep) in ALLOWED_FILES or rel in ALLOWED_FILES:
                continue
            scanned += 1
            try:
                with open(full, "r", encoding="utf-8", errors="replace") as f:
                    for lineno, line in enumerate(f, 1):
                        for tag, pat in PATTERNS:
                            if pat.search(line):
                                hits.append((rel, lineno, tag, line.strip()))
                                break
            except OSError as exc:
                hits.append((rel, 0, "read-error", str(exc)))
    return hits, scanned


def main(argv):
    root = os.getcwd()
    if "--root" in argv:
        idx = argv.index("--root")
        if idx + 1 < len(argv):
            root = argv[idx + 1]
    hits, scanned = scan(root)
    print("check_test_tmp_bounds: scanned=%d files, hits=%d" % (scanned, len(hits)))
    if hits:
        for rel, lineno, tag, text in hits:
            print("  %s:%d: [%s] %s" % (rel, lineno, tag, text))
        print("FAIL: 测试不得使用系统临时目录（%TEMP% 在工作区外）。"
              "请改用 tests/unit/TempDir.h 的 sr_test::temp_root()。")
        return 1
    print("check_test_tmp_bounds: OK（tests/ 内无系统临时目录引用）")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
