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
    python src/Tests/check_test_tmp_bounds.py [--root <repo>] [--testtmp <dir>]

退出码：0 = 干净；1 = 有命中（逐条打印 文件:行: 内容）。

另有一条**只报警不失败**的环境指标：`.build/_testtmp` 总量超过 200 MB 时，
打印总量与最大的前 5 个用例目录。它不改变退出码——那是环境性指标，
真正的失败判据仍是「tests/ 写了系统临时目录」。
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


TMP_WARN_BYTES = 200 * 1024 * 1024


def _dir_size(path):
    total = 0
    for base, _dirs, files in os.walk(path):
        for name in files:
            try:
                total += os.path.getsize(os.path.join(base, name))
            except OSError:
                pass
    return total


def report_testtmp(root, override=None):
    """`.build/_testtmp` 足迹报警（不改变退出码）。"""
    base = override or os.path.join(root, ".build", "_testtmp")
    if not os.path.isdir(base):
        return
    total = _dir_size(base)
    if total <= TMP_WARN_BYTES:
        print("check_test_tmp_bounds: _testtmp=%.1f MB（上限 %d MB，未超）"
              % (total / 1048576.0, TMP_WARN_BYTES // 1048576))
        return
    cases = []
    for name in os.listdir(base):
        path = os.path.join(base, name)
        if os.path.isdir(path):
            cases.append((_dir_size(path), name))
    cases.sort(reverse=True)
    print("WARN: _testtmp 总量 %.1f MB 超过 %d MB 上限（报警，不失败）"
          % (total / 1048576.0, TMP_WARN_BYTES // 1048576))
    for size, name in cases[:5]:
        print("  %.1f MB  %s" % (size / 1048576.0, name))


def main(argv):
    root = os.getcwd()
    if "--root" in argv:
        idx = argv.index("--root")
        if idx + 1 < len(argv):
            root = argv[idx + 1]
    testtmp = None
    if "--testtmp" in argv:
        idx = argv.index("--testtmp")
        if idx + 1 < len(argv):
            testtmp = argv[idx + 1]
    hits, scanned = scan(root)
    print("check_test_tmp_bounds: scanned=%d files, hits=%d" % (scanned, len(hits)))
    report_testtmp(root, testtmp)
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
