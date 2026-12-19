#!/usr/bin/env python3
"""从 scan.json 出分层报告：属性覆盖率按书类别拆开，并标出「引擎不认识」的属性。

分层口径（Captain 指定）：EPUB 版本（2/3）、体积区间、章数区间、语种（zh/en）。
判据来源：引擎支持集由 string_id.h 的 `_foo_bar_` 生成（见 css_props_coverage.py）。

用法：python tests/tools/css_report.py --scan scan.json --string-id ... [--out md]
"""

import argparse
import json
import sys

sys.path.insert(0, __import__("os").path.dirname(__file__))
import css_props_coverage as cov  # noqa: E402

PREFIXES = ("-webkit-", "-moz-", "-ms-", "-o-", "-epub-", "-khtml-")


def stratum(book):
    size_mb = book["size"] / (1 << 20)
    spine = book["spine"]
    out = []
    out.append("EPUB%s" % book["version"] if book["version"] in ("2", "3") else "EPUB?")
    out.append("zh" if book["lang"] == "zh" else "en")
    out.append("<5MB" if size_mb < 5 else ("5-50MB" if size_mb < 50 else ">=50MB"))
    out.append("<20章" if spine < 20 else ("20-200章" if spine < 200 else ">=200章"))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--scan", required=True)
    ap.add_argument("--string-id", default="third_party/litehtml/include/litehtml/string_id.h")
    ap.add_argument("--out", default="")
    ap.add_argument("--top", type=int, default=40)
    args = ap.parse_args()

    books = json.load(open(args.scan, encoding="utf-8"))
    known = cov.engine_known_props(args.string_id)
    n = len(books)

    groups = {}
    for b in books:
        for s in stratum(b):
            groups.setdefault(s, []).append(b)

    lines = []
    lines.append("## 语料构成\n")
    lines.append("| 分层 | 本数 | 占全量 |")
    lines.append("|---|---|---|")
    for s in sorted(groups, key=lambda k: -len(groups[k])):
        lines.append("| %s | %d | %.1f%% |" % (s, len(groups[s]), 100.0 * len(groups[s]) / n))
    lines.append("")

    # 属性覆盖（整体 + 三层关键分层）
    cover = {}
    for b in books:
        for p in b["props"]:
            cover.setdefault(p, set()).add(id(b))
    keys = ["EPUB2", "EPUB3", "zh", "en"]
    key_books = {k: {id(b) for b in books if k in stratum(b)} for k in keys}

    rows = sorted(cover.items(), key=lambda kv: (-len(kv[1]), kv[0]))
    unknown = [r for r in rows if r[0] not in known]
    known_rows = [r for r in rows if r[0] in known]

    def pct(sub, total):
        return "%.0f%%" % (100.0 * len(sub) / total) if total else "-"

    def table(rs, title, limit):
        lines.append("### %s\n" % title)
        lines.append("| 属性 | 书数 | 覆盖 | EPUB2 | EPUB3 | 中文 | 英文 |")
        lines.append("|---|---|---|---|---|---|---|")
        for p, ids in rs[:limit]:
            lines.append("| `%s` | %d | %.1f%% | %s | %s | %s | %s |" % (
                p, len(ids), 100.0 * len(ids) / n,
                pct(ids & key_books["EPUB2"], len(key_books["EPUB2"])),
                pct(ids & key_books["EPUB3"], len(key_books["EPUB3"])),
                pct(ids & key_books["zh"], len(key_books["zh"])),
                pct(ids & key_books["en"], len(key_books["en"]))))
        lines.append("")

    table(known_rows, "引擎支持的属性（前 %d，说明语料长什么样）" % args.top, args.top)
    table(unknown, "引擎**不**认识的属性（静默丢弃，前 %d）" % args.top, args.top)

    # 前缀可修复面
    fix = {}
    for b in books:
        for p in b["props"]:
            for pre in PREFIXES:
                if p.startswith(pre) and p[len(pre):] in known:
                    fix.setdefault(p[len(pre):], set()).add(id(b))
    lines.append("### 前缀可修复（无前缀目标被引擎支持）\n")
    lines.append("| 目标属性 | 书数 | 覆盖 |")
    lines.append("|---|---|---|")
    for base, ids in sorted(fix.items(), key=lambda kv: -len(kv[1]))[:20]:
        lines.append("| `%s` | %d | %.1f%% |" % (base, len(ids), 100.0 * len(ids) / n))
    allfix = set()
    for ids in fix.values():
        allfix |= ids
    lines.append("")
    lines.append("受影响的不同书：**%d 本（%.1f%%）**" % (len(allfix), 100.0 * len(allfix) / n))
    lines.append("")

    # 内联独占：只出现在 <style>/style="" 里的属性
    inline_only = {}
    for b in books:
        css_only = set(b["props"]) - set(b["inline_props"])
        for p in set(b["inline_props"]) - css_only:
            inline_only.setdefault(p, set()).add(id(b))
    lines.append("### 只出现在内联 CSS（<style>/style=）的属性（前 15）\n")
    lines.append("| 属性 | 书数 | 覆盖 |")
    lines.append("|---|---|---|")
    for p, ids in sorted(inline_only.items(), key=lambda kv: -len(kv[1]))[:15]:
        lines.append("| `%s` | %d | %.1f%% |" % (p, len(ids), 100.0 * len(ids) / n))
    lines.append("")

    text = "\n".join(lines)
    if args.out:
        open(args.out, "w", encoding="utf-8", newline="\n").write(text + "\n")
        print("[WROTE] %s" % args.out, file=sys.stderr)
    else:
        print(text)


if __name__ == "__main__":
    main()
