#!/usr/bin/env python3
"""EPUB 语料一次性扫描：每本书的元数据 + CSS 属性集合，落 JSON 缓存。

为什么要缓存：语料 10.44 GB，扫一遍几分钟；所有分层统计（版本/章数/体积/语种）
都从同一份缓存出，避免多跑几遍还口径不一致。

元数据口径：
  version  —— OPF 里 <package version="..."> 的主版本号（2 / 3 / ?）
  spine    —— spine 的 itemref 数量（章数量级）
  lang     —— OPF 的 dc:language（缺则按正文 CJK 比例猜 zh/en）
  props    —— 该书出现的 CSS 属性名集合（外部 .css + 内联 <style> + style="" 属性）
  inline   —— 其中有多少属性只出现在内联（<style>/style=""）里

用法：
  python tests/tools/css_corpus_scan.py --corpus "C:\\Users\\...\\EPUB TEST" --out scan.json
"""

import argparse
import json
import os
import re
import sys
import zipfile

CSS_ENTRY_RE = re.compile(r"\.css$", re.I)
HTML_ENTRY_RE = re.compile(r"\.(x?html?|htm)$", re.I)
STYLE_BLOCK_RE = re.compile(r"<style[^>]*>(.*?)</style>", re.I | re.S)
STYLE_ATTR_RE = re.compile(r"""style\s*=\s*["']([^"']*)["']""", re.I)
PROP_RE = re.compile(r"(?:^|[;{\s])(-?[a-zA-Z][a-zA-Z-]{1,40})\s*:")
COMMENT_RE = re.compile(r"/\*.*?\*/", re.S)
URL_RE = re.compile(r"url\([^)]*\)", re.I)
DC_LANG_RE = re.compile(r"<dc:language[^>]*>([^<]*)", re.I)
VER_RE = re.compile(r"""<package[^>]*version\s*=\s*["']([^"']+)""", re.I)
SPINE_RE = re.compile(r"<spine[^>]*>(.*?)</spine>", re.I | re.S)
ITEMREF_RE = re.compile(r"<itemref\b", re.I)
MAX_ENTRY = 8 * 1024 * 1024


def props_in(css):
    css = COMMENT_RE.sub(" ", css)
    css = URL_RE.sub("url()", css)
    for m in PROP_RE.finditer(css):
        name = m.group(1).lower()
        if name in ("http", "https", "data", "progid", "expression", "src"):
            continue
        yield name


def scan_book(path):
    info = {"path": path, "size": os.path.getsize(path), "version": "?", "spine": 0,
            "lang": "?", "props": set(), "inline_props": set()}
    with zipfile.ZipFile(path) as z:
        names = z.namelist()
        # OPF：META-INF/container.xml 指向的 rootfile；退化时取第一个 .opf
        opf = None
        try:
            cont = z.read("META-INF/container.xml").decode("utf-8", "replace")
            m = re.search(r"""full-path\s*=\s*["']([^"']+)""", cont, re.I)
            if m:
                opf = m.group(1)
        except Exception:
            pass
        if opf is None:
            opf = next((n for n in names if n.lower().endswith(".opf")), None)
        if opf:
            try:
                text = z.read(opf).decode("utf-8", "replace")
                mv = VER_RE.search(text)
                if mv:
                    info["version"] = mv.group(1).strip()[:1] or "?"
                msp = SPINE_RE.search(text)
                if msp:
                    info["spine"] = len(ITEMREF_RE.findall(msp.group(1)))
                ml = DC_LANG_RE.search(text)
                if ml:
                    info["lang"] = ml.group(1).strip().lower()[:5] or "?"
            except Exception:
                pass

        cjk = 0
        latin = 0
        for name in names:
            try:
                zi = z.getinfo(name)
            except KeyError:
                continue
            if zi.file_size > MAX_ENTRY:
                continue
            try:
                if CSS_ENTRY_RE.search(name):
                    got = set(props_in(z.read(zi).decode("utf-8", "replace")))
                    info["props"] |= got
                elif HTML_ENTRY_RE.search(name):
                    html = z.read(zi).decode("utf-8", "replace")
                    inline = set()
                    for block in STYLE_BLOCK_RE.findall(html):
                        inline |= set(props_in(block))
                    for attr in STYLE_ATTR_RE.findall(html):
                        inline |= set(props_in(";" + attr))
                    info["props"] |= inline
                    info["inline_props"] |= inline
                    if len(html) > 2000:
                        cjk += sum(1 for ch in html[:40000] if "\u4e00" <= ch <= "\u9fff")
                        latin += sum(1 for ch in html[:40000] if "a" <= ch.lower() <= "z")
            except Exception:
                continue
        if info["lang"] in ("?", ""):
            info["lang"] = "zh" if cjk > latin else "en"
        else:
            info["lang"] = "zh" if info["lang"].startswith("zh") else "en"
    info["props"] = sorted(info["props"])
    info["inline_props"] = sorted(info["inline_props"])
    return info


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--corpus", required=True)
    ap.add_argument("--out", required=True)
    args = ap.parse_args()

    books = []
    for root, _d, files in os.walk(args.corpus):
        for f in files:
            if f.lower().endswith(".epub"):
                books.append(os.path.join(root, f))
    books.sort()
    print("[INFO] 发现 %d 本 EPUB（%.2f GB）" % (
        len(books), sum(os.path.getsize(b) for b in books) / (1 << 30)), file=sys.stderr)

    out = []
    bad = 0
    for i, path in enumerate(books):
        try:
            out.append(scan_book(path))
        except Exception as exc:
            bad += 1
            print("[WARN] %s: %s" % (path, exc), file=sys.stderr)
        if (i + 1) % 40 == 0:
            print("[INFO] %d/%d" % (i + 1, len(books)), file=sys.stderr)
            sys.stderr.flush()

    with open(args.out, "w", encoding="utf-8") as f:
        json.dump(out, f, ensure_ascii=False)
    print("[WROTE] %s：%d 本（失败 %d）" % (args.out, len(out), bad), file=sys.stderr)


if __name__ == "__main__":
    main()
