# -*- coding: utf-8 -*-
"""把 src/ 目录打成竖排测试夹具 EPUB（mimetype 必须首条且 STORED）。

用法：python tests/fixtures/vertical/pack_epub.py
产出：tests/fixtures/vertical/sunzi-vertical.epub
"""
import io
import os
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, "src")
OUT = os.path.join(HERE, "sunzi-vertical.epub")

ORDER = ["content.opf", "nav.xhtml", "toc.ncx", "style.css",
         "ch01.xhtml", "ch02.xhtml", "ch03.xhtml", "ch04.xhtml",
         "ch05.xhtml", "ch06.xhtml"]


def main():
    container = (
        '<?xml version="1.0" encoding="utf-8"?>\n'
        '<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container">\n'
        "  <rootfiles>\n"
        '    <rootfile full-path="content.opf" media-type="application/oebps-package+xml"/>\n'
        "  </rootfiles>\n"
        "</container>\n"
    )
    if os.path.exists(OUT):
        os.remove(OUT)
    with zipfile.ZipFile(OUT, "w") as z:
        info = zipfile.ZipInfo("mimetype")
        info.compress_type = zipfile.ZIP_STORED
        z.writestr(info, "application/epub+zip")
        z.writestr("META-INF/container.xml", container, zipfile.ZIP_DEFLATED)
        for name in ORDER:
            path = os.path.join(SRC, name)
            if not os.path.exists(path):
                print("MISSING", name)
                return 2
            z.write(path, name, zipfile.ZIP_DEFLATED)
    print("wrote %s (%d bytes)" % (OUT, os.path.getsize(OUT)))
    with zipfile.ZipFile(OUT) as z:
        print("entries:", z.namelist())
        assert z.namelist()[0] == "mimetype"
        assert z.testzip() is None
    return 0


if __name__ == "__main__":
    sys.exit(main())
