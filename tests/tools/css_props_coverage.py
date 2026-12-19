#!/usr/bin/env python3
"""统计 EPUB 语料里 CSS 属性的「按书去重」覆盖率，并标注引擎是否认识该属性。

为什么按书去重：一本烂书把 `margin:0` 重复一万次不代表它重要；真正决定要不要修的
是「有多少本不同的书用到它」。

「引擎是否认识」的判据取自 litehtml 源码，不是猜的：
    third_party/litehtml/include/litehtml/string_id.h 里 `_foo_bar_` 形式的属性 id
    → 转成 kebab 名 `foo-bar`。解析器只按这些 id 识别属性；不在集合里的属性名
    会被**静默丢弃**（不报错、不生效）——这正是本脚本要抓的东西。

用法：
    python tests/tools/css_props_coverage.py --corpus <目录> [--limit N] [--out 文件]
    python tests/tools/css_props_coverage.py --corpus data          # 冒烟（少量样本）
"""

import argparse
import collections
import os
import re
import sys
import zipfile

CSS_ENTRY_RE = re.compile(r"\.css$", re.I)
HTML_ENTRY_RE = re.compile(r"\.(x?html?|htm)$", re.I)
STYLE_BLOCK_RE = re.compile(r"<style[^>]*>(.*?)</style>", re.I | re.S)
PROP_RE = re.compile(r"(?:^|[;{\s])(-?[a-zA-Z][a-zA-Z-]{1,40})\s*:")
# 声明块内的注释与字符串会让正则误判，先粗剥一刀（够用，不必精确到 token 级）
COMMENT_RE = re.compile(r"/\*.*?\*/", re.S)
URL_RE = re.compile(r"url\([^)]*\)", re.I)


def engine_known_props(string_id_path):
    """从 string_id.h 抽出所有属性 id，转成 kebab 名集合。"""
    text = open(string_id_path, encoding="utf-8", errors="replace").read()
    names = set()
    for raw in re.findall(r"_([a-z0-9_]+)_", text):
        # `_background_color_` → `background-color`；`__litehtml_border_spacing_x_` 这类内部名跳过
        if raw.startswith("litehtml") or raw.startswith("tag"):
            continue
        names.add(raw.replace("_", "-"))
    return names


def css_texts(epub_path):
    """产出这本书里所有 CSS 文本（外部 .css + 内联 <style>）。"""
    with zipfile.ZipFile(epub_path) as z:
        for info in z.infolist():
            if info.file_size > 8 * 1024 * 1024:   # 单条目上限，防解压炸弹
                continue
            name = info.filename
            try:
                if CSS_ENTRY_RE.search(name):
                    yield z.read(info).decode("utf-8", "replace")
                elif HTML_ENTRY_RE.search(name):
                    html = z.read(info).decode("utf-8", "replace")
                    for block in STYLE_BLOCK_RE.findall(html):
                        yield block
            except Exception:
                continue


def props_in(css):
    css = COMMENT_RE.sub(" ", css)
    css = URL_RE.sub("url()", css)
    for m in PROP_RE.finditer(css):
        name = m.group(1).lower()
        # 过滤伪类/选择器误命中（:hover 之类不会出现在 `prop:` 位置，但 `a:hover{` 会）
        if name in ("http", "https", "data", "progid", "expression"):
            continue
        yield name


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--corpus", required=True)
    ap.add_argument("--string-id", default="third_party/litehtml/include/litehtml/string_id.h")
    ap.add_argument("--limit", type=int, default=0, help="只扫描前 N 本（冒烟用）")
    ap.add_argument("--out", default="")
    args = ap.parse_args()

    known = engine_known_props(args.string_id)
    books = []
    for root, _dirs, files in os.walk(args.corpus):
        for f in files:
            if f.lower().endswith(".epub"):
                books.append(os.path.join(root, f))
    books.sort()
    if args.limit:
        books = books[: args.limit]

    per_book = collections.defaultdict(set)
    ok_books = 0
    for i, path in enumerate(books):
        try:
            seen = set()
            for css in css_texts(path):
                seen.update(props_in(css))
            if not seen:
                continue
            ok_books += 1
            for p in seen:
                per_book[p].add(i)
        except Exception as exc:  # 损坏的 epub 跳过但不静默
            print("[WARN] %s: %s" % (path, exc), file=sys.stderr)

    total = ok_books or 1
    rows = sorted(per_book.items(), key=lambda kv: (-len(kv[1]), kv[0]))

    out = []
    out.append("| 属性 | 书数 | 覆盖率 | 引擎认识 |")
    out.append("|---|---|---|---|")
    for prop, book_ids in rows:
        mark = "是" if prop in known else "**否（静默丢弃）**"
        out.append("| `%s` | %d | %.1f%% | %s |" % (prop, len(book_ids), 100.0 * len(book_ids) / total, mark))

    text = "\n".join(out)
    if args.out:
        open(args.out, "w", encoding="utf-8", newline="\n").write(text + "\n")
        print("[WROTE] %s（%d 个属性 / %d 本书）" % (args.out, len(rows), ok_books))
    else:
        print(text)

    unknown = [(p, len(ids)) for p, ids in rows if p not in known]
    print("\n[SUMMARY] 扫到 %d 本书；属性 %d 个；其中引擎不认识 %d 个（按覆盖率排序）:"
          % (ok_books, len(rows), len(unknown)), file=sys.stderr)
    for p, n in unknown[:25]:
        print("   %-28s %d 本 (%.1f%%)" % (p, n, 100.0 * n / total), file=sys.stderr)


if __name__ == "__main__":
    main()
