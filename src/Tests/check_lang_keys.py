#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""语言包完整性断言（硬编码清理批次的守护测试）。

检查：
  1. zh-CN / en-US 两份键集完全对称（防只加一份导致英文界面回退 key）；
  2. 单份文件内无重复 key（后者会静默覆盖前者）；
  3. 本批次新增 key 两份都在（防漏加）；
  4. 源码引用键（形如 `dlg./stats./msg./...` 的字符串字面量）⊆ 语言包；
  5. 所有 value 非空、文件为合法 UTF-8。

用法：python src/Tests/check_lang_keys.py   （从仓库根目录或任意目录均可）
"""
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
ZH = os.path.join(ROOT, "assets", "lang", "zh-CN.lang")
EN = os.path.join(ROOT, "assets", "lang", "en-US.lang")

# 本批次（硬编码全量清理）新增的 key：任一份缺失都要报错。
REQUIRED_NEW_KEYS = [
    "dlg.filter.exe",
    "dlg.filter.ps1",
    "dlg.filter.reg",
    "dlg.filter.image",
    "dlg.filter.book",
    "dlg.open",
    "stats.chapter.unit.h",
    "stats.chapter.unit.m",
    "stats.chapter.unit.s",
    # S1/S2：坏库归档 / 暂不可用提示（统计页常驻行 + 启动状态栏各一条）
    "stats.db.recovered",
    "stats.db.unavailable",
    "status.db_recovered",
    "status.db_unavailable",
]

# 取词断言：这几句是「译文作数据、%s 作格式」的用法（CWE-134 防护），
# 少了 %s 提示里就报不出归档文件名，等于用户看不出东西去哪了。
# 运行时拼接的键前缀登记（2026-12-22 加）：
# 静态扫描只能看见 tr("字面量")；`tr(std::string("status.item.") + name)` 这类
# **运行时构造的键**它完全看不见 —— 2026-12-22 就漏掉了 `status.item.section`，
# 界面直接露出 `status.item.section` / `status.section1/543`。
# 所以把「前缀 → 该前缀下必须存在的完整键」显式登记，构建期对着两份语言包断言。
CONSTRUCTED_KEY_PREFIXES = {
    # 状态栏右键菜单标签：HostContract.cpp 的 kStatusMenuKeys ↔ status.item.<key>
    "status.item.": [
        "page", "progress", "section", "format", "font_size", "line_height",
        "encoding", "time", "zoom", "doc_width", "frame_rate", "render_speed",
        "perf_detail", "open_time",
    ],
}

REQUIRED_PLACEHOLDERS = {
    "stats.db.recovered": "%s",
    "status.db_recovered": "%s",
}

# 源码引用键守护（SIMP-101）：静态扫描 src/ 中形如 `stats.kpi.books` 的字面量。
# 旧守护只查两份对称，源码引用而两份都缺的 61 个键恒绿 —— 运行时靠 tr_or 的中文
# fallback 兜底，英文界面直接说中文。这里把「源码引用键 ⊆ 语言包」变成硬断言。
# 只扫前缀像键的字面量；注释里的示例不算；测试源码（src/Tests、TestHooks、Diag*）
# 不是产品文案来源，排除。
SOURCE_KEY_PREFIXES = (
    "dlg.", "stats.", "msg.", "theme.", "shortcut.", "popup.", "menu.", "status.",
    "ui.", "home.", "export.", "search.", "palette.", "bookfmt.",
)
SOURCE_KEY_RE = re.compile(r"^[a-z][a-z0-9_]*(\.[a-z0-9_]+)+$")


def strip_comments(text):
    """去掉 // 与 /* */ 注释，保留字符串字面量（不把字符串里的 // 当注释）。"""
    out = []
    i = 0
    n = len(text)
    quote = None
    while i < n:
        c = text[i]
        if quote is None:
            if c == "/" and i + 1 < n and text[i + 1] == "/":
                j = text.find("\n", i)
                i = n if j < 0 else j
                continue
            if c == "/" and i + 1 < n and text[i + 1] == "*":
                j = text.find("*/", i + 2)
                i = n if j < 0 else j + 2
                continue
            if c == '"' or c == "'":
                quote = c
            out.append(c)
            i += 1
            continue
        if c == "\\":
            out.append(c)
            if i + 1 < n:
                out.append(text[i + 1])
            i += 2
            continue
        if c == quote:
            quote = None
        out.append(c)
        i += 1
    return "".join(out)


def scan_source_keys():
    """返回 {key: [file:line, ...]}：源码引用但不在语言包里的候选键。"""
    src_root = os.path.join(ROOT, "src")
    lit = re.compile(r'"([^"]*)"')
    found = {}
    for dirpath, _dirs, files in os.walk(src_root):
        for name in files:
            if not name.endswith((".cpp", ".h")):
                continue
            path = os.path.join(dirpath, name)
            rel = os.path.relpath(path, ROOT).replace("\\", "/")
            if (rel.startswith("src/Tests") or rel.startswith("src/App/TestHooks")
                    or "Diag" in rel):
                continue
            with open(path, encoding="utf-8", errors="replace") as fh:
                body = strip_comments(fh.read())
            for lineno, line in enumerate(body.split("\n"), 1):
                for m in lit.finditer(line):
                    value = m.group(1)
                    if value.startswith(SOURCE_KEY_PREFIXES) and SOURCE_KEY_RE.match(value):
                        found.setdefault(value, []).append("%s:%d" % (rel, lineno))
    return found


def load(path):
    entries = {}
    duplicates = []
    with open(path, encoding="utf-8") as fh:
        for lineno, raw in enumerate(fh, 1):
            line = raw.rstrip("\r\n")
            if not line or line.lstrip().startswith("#"):
                continue
            if "|" not in line:
                continue
            key, value = line.split("|", 1)
            key = key.strip()
            if not key:
                continue
            if key in entries:
                duplicates.append((key, lineno))
            entries[key] = value
    return entries, duplicates


def main():
    errors = []
    for path in (ZH, EN):
        if not os.path.isfile(path):
            errors.append("missing lang file: " + path)

    zh, dup_zh = load(ZH)
    en, dup_en = load(EN)

    for name, dups in (("zh-CN", dup_zh), ("en-US", dup_en)):
        for key, lineno in dups:
            errors.append("%s: duplicate key %s at line %d" % (name, key, lineno))

    only_zh = sorted(set(zh) - set(en))
    only_en = sorted(set(en) - set(zh))
    if only_zh:
        errors.append("keys only in zh-CN: " + ", ".join(only_zh))
    if only_en:
        errors.append("keys only in en-US: " + ", ".join(only_en))

    for table, name in ((zh, "zh-CN"), (en, "en-US")):
        for key in REQUIRED_NEW_KEYS:
            if key not in table:
                errors.append("%s: required key missing: %s" % (name, key))
            elif not table[key].strip():
                errors.append("%s: required key has empty value: %s" % (name, key))

    for key, token in REQUIRED_PLACEHOLDERS.items():
        for table, name in ((zh, "zh-CN"), (en, "en-US")):
            if key in table and token not in table[key]:
                errors.append("%s: key %s must contain placeholder %s" % (name, key, token))

    # 其余空值只告警不判失败：statusbar 相关键由状态栏专项另行处理，
    # 本脚本的硬断言范围是本批次新增 key + 两份键集对称性。
    for table, name in ((zh, "zh-CN"), (en, "en-US")):
        for key, value in table.items():
            if not value.strip() and key not in REQUIRED_NEW_KEYS:
                print("WARN: %s: empty value for key: %s" % (name, key))

    # 运行时拼键的前缀登记检查（见 CONSTRUCTED_KEY_PREFIXES 注释）。
    for prefix, names in CONSTRUCTED_KEY_PREFIXES.items():
        for name in names:
            full = prefix + name
            for table, label in ((zh, "zh-CN"), (en, "en-US")):
                if full not in table:
                    errors.append("%s: constructed key missing: %s" % (label, full))
                elif not table[full].strip():
                    errors.append("%s: constructed key has empty value: %s" % (label, full))

    # 源码引用键 ⊆ 语言包（SIMP-101）：源码引用了、两份语言包都没有的键，运行时
    # 只能落到 tr_or 的中文 fallback（英文界面出中文）。这里逐键列出，一并给出首个引用点。
    referenced = scan_source_keys()
    for key in sorted(referenced):
        if key in zh:
            continue
        errors.append("source-referenced key missing from lang packs: %s (e.g. %s)"
                      % (key, referenced[key][0]))

    if errors:
        for e in errors:
            print("FAIL:", e)
        print("check_lang_keys: %d error(s)" % len(errors))
        return 1

    print("check_lang_keys: %d keys per file, symmetric; %d required new keys present; "
          "%d constructed-key prefixes checked; %d source-referenced key literals covered"
          % (len(zh), len(REQUIRED_NEW_KEYS), sum(len(v) for v in CONSTRUCTED_KEY_PREFIXES.values()),
             sum(1 for k in referenced if k in zh)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
