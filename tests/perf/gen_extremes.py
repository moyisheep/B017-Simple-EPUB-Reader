#!/usr/bin/env python3
"""生成「打开预算」守护用的极端样本（SIMP-21）。

只用标准库（zipfile + zlib + struct），不依赖 ImageMagick/Pillow：
48MP 那张图是这里手写 PNG 编码器生成的（平滑渐变，压缩后很小）。

用法：python tests/perf/gen_extremes.py [--out tests/fixtures/extremes]
产物：
  long-chapter-100k.txt  单章 10 万汉字（纯文本）
  long-chapter-100k.html 同上，XHTML
  one-image-8000x6000.epub  3 页，每页一张 8000x6000 PNG（48 MP）
  many-chapters-1200.epub   1200 章小章书（spine 压力）
  nav-5000.epub             单章 + 5000 项 nav（目录压力）
"""
import argparse
import os
import struct
import zipfile
import zlib

CHUNK_BYTES = 112  # 单个 XHTML 约 112+ 字节，1200 章仍是很小的文件


def png_bytes(width, height):
    """8 位 RGB PNG：横向渐变 + 方块条纹。逐行用切片赋值（C 速度）而不是逐像素循环，
    48 MP 也能在几秒内生成；内容是平滑渐变，压缩后很小。"""
    red = bytes((x * 255) // max(1, width - 1) for x in range(width))
    block = bytes([255]) * 137 + bytes([0]) * 137
    block_shift = block[137:] + block[:137]
    row = bytearray(width * 3 + 1)
    row[0] = 0  # filter type 0
    row[1::3] = red
    comp = zlib.compressobj(9)
    pieces = []
    for y in range(height):
        g = bytes([(y * 255) // max(1, height - 1)]) * width
        tile = block_shift if ((y // 137) % 2) else block
        blue = (tile * (width // len(tile) + 2))[:width]
        row[2::3] = g
        row[3::3] = blue
        pieces.append(comp.compress(bytes(row)))
    pieces.append(comp.flush())
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)

    def chunk(tag, data):
        return (struct.pack(">I", len(data)) + tag + data +
                struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))

    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) +
            chunk(b"IDAT", b"".join(pieces)) + chunk(b"IEND", b""))


def long_text():
    sentence = "山川之美古来共谈高峰入云清流见底两岸石壁五色交辉青林翠竹四时俱备"
    unit = sentence * 4
    out = []
    total = 0
    index = 1
    while total < 100000:
        piece = "第%d句。" % index + unit
        out.append(piece)
        total += len(piece)
        index += 1
    return "".join(out)[:100000]


def write_zip(path, entries):
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as z:
        for name, data in entries:
            z.writestr(name, data)


def container_xml():
    return ('<?xml version="1.0" encoding="utf-8"?>'
            '<container version="1.0" '
            'xmlns="urn:oasis:names:tc:opendocument:xmlns:container">'
            '<rootfiles><rootfile full-path="OEBPS/content.opf" '
            'media-type="application/oebps-package+xml"/></rootfiles></container>')


def page_xhtml(body, title):
    return ('<?xml version="1.0" encoding="utf-8"?>'
            '<html xmlns="http://www.w3.org/1999/xhtml"><head><meta charset="utf-8"/>'
            '<title>' + title + '</title>'
            '<style>body{margin:0}img{display:block;width:100%}</style></head>'
            '<body>' + body + '</body></html>')


def make_one_image(out_dir):
    img = png_bytes(8000, 6000)
    items = []
    pages = []
    for i in range(1, 4):
        href = "page%d.xhtml" % i
        items.append('<item id="p%d" href="%s" media-type="application/xhtml+xml"/>' % (i, href))
        pages.append((href, page_xhtml(
            '<img src="big.png" alt=""/><p>第 %d 页</p>' % i, "Page %d" % i)))
    items.append('<item id="img" href="big.png" media-type="image/png"/>')
    items.append('<item id="ncx" href="toc.ncx" media-type="application/x-dtbncx+xml"/>')
    spine = "".join('<itemref idref="p%d"/>' % i for i in range(1, 4))
    opf = ('<?xml version="1.0" encoding="utf-8"?>'
           '<package xmlns="http://www.idpf.org/2007/opf" version="2.0" unique-identifier="id">'
           '<metadata xmlns:dc="http://purl.org/dc/elements/1.1/">'
           '<dc:title>one image 8000x6000</dc:title><dc:identifier id="id">sr-extreme-image'
           '</dc:identifier><dc:language>zh</dc:language></metadata>'
           '<manifest>' + "".join(items) + '</manifest>'
           '<spine toc="ncx">' + spine + '</spine></package>')
    navpoints = "".join(
        '<navPoint id="n%d" playOrder="%d"><navLabel><text>第 %d 页</text></navLabel>'
        '<content src="page%d.xhtml"/></navPoint>' % (i, i, i, i) for i in range(1, 4))
    ncx = ('<?xml version="1.0" encoding="utf-8"?>'
           '<ncx xmlns="http://www.daisy.org/z3986/2005/ncx/" version="2005-1">'
           '<head/><docTitle><text>one image</text></docTitle><navMap>' + navpoints +
           '</navMap></ncx>')
    entries = [("mimetype", "application/epub+zip"), ("META-INF/container.xml", container_xml()),
               ("OEBPS/content.opf", opf), ("OEBPS/toc.ncx", ncx), ("OEBPS/big.png", img)]
    entries += [("OEBPS/" + href, data) for href, data in pages]
    write_zip(os.path.join(out_dir, "one-image-8000x6000.epub"), entries)


def make_many_chapters(out_dir, chapters=1200):
    items = []
    pages = []
    for i in range(1, chapters + 1):
        href = "c%d.xhtml" % i
        items.append('<item id="c%d" href="%s" media-type="application/xhtml+xml"/>' % (i, href))
        pages.append((href, page_xhtml("<p>第 %d 章：这一章只有一句话，用来压 spine 条目数。</p>"
                                       % i, "第 %d 章" % i)))
    items.append('<item id="ncx" href="toc.ncx" media-type="application/x-dtbncx+xml"/>')
    spine = "".join('<itemref idref="c%d"/>' % i for i in range(1, chapters + 1))
    opf = ('<?xml version="1.0" encoding="utf-8"?>'
           '<package xmlns="http://www.idpf.org/2007/opf" version="2.0" unique-identifier="id">'
           '<metadata xmlns:dc="http://purl.org/dc/elements/1.1/">'
           '<dc:title>many chapters ' + str(chapters) +
           '</dc:title><dc:identifier id="id">sr-extreme-manych</dc:identifier>'
           '<dc:language>zh</dc:language></metadata>'
           '<manifest>' + "".join(items) + '</manifest>'
           '<spine toc="ncx">' + spine + '</spine></package>')
    navpoints = "".join(
        '<navPoint id="n%d" playOrder="%d"><navLabel><text>第 %d 页</text></navLabel>'
        '<content src="c%d.xhtml"/></navPoint>' % (i, i, i, i) for i in range(1, chapters + 1))
    ncx = ('<?xml version="1.0" encoding="utf-8"?>'
           '<ncx xmlns="http://www.daisy.org/z3986/2005/ncx/" version="2005-1">'
           '<head/><docTitle><text>many</text></docTitle><navMap>' + navpoints +
           '</navMap></ncx>')
    entries = [("mimetype", "application/epub+zip"), ("META-INF/container.xml", container_xml()),
               ("OEBPS/content.opf", opf), ("OEBPS/toc.ncx", ncx)]
    entries += [("OEBPS/" + href, data) for href, data in pages]
    write_zip(os.path.join(out_dir, "many-chapters-%d.epub" % chapters), entries)


def make_nav(out_dir, count=5000):
    items = ['<item id="c1" href="c1.xhtml" media-type="application/xhtml+xml"/>',
             '<item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" '
             'properties="nav"/>']
    links = []
    for i in range(count):
        anchor = "a%d" % i
        links.append('<p><a href="c1.xhtml#%s">目录项 %d</a></p>' % (anchor, i + 1))
    nav_xhtml = ('<?xml version="1.0" encoding="utf-8"?>'
                 '<html xmlns="http://www.w3.org/1999/xhtml" '
                 'xmlns:epub="http://www.idpf.org/2007/ops"><head><meta charset="utf-8"/>'
                 '<title>nav</title></head><body><nav epub:type="toc" id="toc"><h1>目录</h1>'
                 + "".join(links) + '</nav></body></html>')
    anchors = "".join('<p id="a%d">第 %d 项正文</p>' % (i, i + 1) for i in range(count))
    chapter = page_xhtml(anchors, "chapter")
    spine = '<itemref idref="c1"/>'
    opf = ('<?xml version="1.0" encoding="utf-8"?>'
           '<package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="id">'
           '<metadata xmlns:dc="http://purl.org/dc/elements/1.1/">'
           '<dc:title>nav ' + str(count) +
           '</dc:title><dc:identifier id="id">sr-extreme-nav</dc:identifier>'
           '<dc:language>zh</dc:language></metadata>'
           '<manifest>' + "".join(items) + '</manifest>'
           '<spine>' + spine + '</spine></package>')
    entries = [("mimetype", "application/epub+zip"), ("META-INF/container.xml", container_xml()),
               ("OEBPS/content.opf", opf), ("OEBPS/nav.xhtml", nav_xhtml),
               ("OEBPS/c1.xhtml", chapter)]
    write_zip(os.path.join(out_dir, "nav-%d.epub" % count), entries)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join("tests", "fixtures", "extremes"))
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)

    text = long_text()
    with open(os.path.join(args.out, "long-chapter-100k.txt"), "w", encoding="utf-8",
              newline="\n") as f:
        f.write(text)
    with open(os.path.join(args.out, "long-chapter-100k.html"), "w", encoding="utf-8",
              newline="\n") as f:
        f.write(page_xhtml("<p>" + text + "</p>", "long chapter"))

    make_one_image(args.out)
    make_many_chapters(args.out)
    make_nav(args.out)

    for name in sorted(os.listdir(args.out)):
        print("%s: %d bytes" % (name, os.path.getsize(os.path.join(args.out, name))))


if __name__ == "__main__":
    main()
