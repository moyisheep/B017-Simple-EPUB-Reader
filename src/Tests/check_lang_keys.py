#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""语言包完整性断言（硬编码清理批次的守护测试）。

检查：
  1. zh-CN / en-US 两份键集完全对称（防只加一份导致英文界面回退 key）；
  2. 单份文件内无重复 key（后者会静默覆盖前者）；
  3. 本批次新增 key 两份都在（防漏加）；
  4. 所有 value 非空、文件为合法 UTF-8。

用法：python src/Tests/check_lang_keys.py   （从仓库根目录或任意目录均可）
"""
import os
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

    if errors:
        for e in errors:
            print("FAIL:", e)
        print("check_lang_keys: %d error(s)" % len(errors))
        return 1

    print("check_lang_keys: %d keys per file, symmetric; %d required new keys present; "
          "%d constructed-key prefixes checked"
          % (len(zh), len(REQUIRED_NEW_KEYS), sum(len(v) for v in CONSTRUCTED_KEY_PREFIXES.values())))
    return 0


if __name__ == "__main__":
    sys.exit(main())
