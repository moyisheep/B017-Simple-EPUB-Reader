#!/usr/bin/env python3
"""主题 token 防复发检查（C6「设计从长远看」）。

两条判据，任一命中即失败：

1. `src/Core/Theme.h` 的 `ThemeTokens` 里出现**控件级命名**的字段
   （menu_ / popup_ / find_ / toc_ / btn_ / dialog_ / card_）——
   控件级命名会一路长出 toc_hover / btn_hover / tab_active，每个控件各漂一点，
   加第四套主题要重挑几十个值。状态与抬升只能走 token + elevation。
   （既有 `find_popup_*` 三个字段是上一代遗留，五条线合完再统一清理，此处豁免。）

2. `src/App` 与 `src/Core` 里出现**带引号的裸颜色** `"#RRGGBB"`——
   裸 hex 在别的主题下会不可见或撞色，是真实的跨主题缺陷。
   只认引号内的写法：`0x10FFFF` 这类是码点、`0x004000` 是位掩码，不是颜色。

用法：python src/Tests/check_theme_tokens.py
退出码：0 = 通过；1 = 命中。
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SRC = os.path.join(ROOT, "src")

FORBIDDEN_PREFIX = re.compile(r"^\s*ColorRGBA8\s+(menu_|popup_|find_|toc_|btn_|dialog_|card_)\w+")
HEX_LITERAL = re.compile(r'("#[0-9A-Fa-f]{6}")')
LEGACY_FIELD_PREFIX_OK = ("find_popup_",)
THEME_FILES = {"theme.h", "theme.cpp", "customtheme.h", "customtheme.cpp"}
SCAN_ROOTS = ("App", "Core")
# 既有例外（别人的文件，属各自收尾项）：名单只减不增。
KNOWN_HEX_EXCEPTIONS = {
    "src/App/AppSettings.h",
    "src/App/Panels.cpp",
}


def read(path):
    with open(path, "r", encoding="utf-8", errors="replace") as fh:
        return fh.read()


def main():
    fails = []

    theme_h = os.path.join(SRC, "Core", "Theme.h")
    text = read(theme_h)
    start = text.find("struct ThemeTokens")
    end = text.find("};", start)
    struct_body = text[start:end] if start >= 0 else ""
    for line in struct_body.splitlines():
        if not FORBIDDEN_PREFIX.match(line):
            continue
        if line.strip().split()[1].startswith(LEGACY_FIELD_PREFIX_OK):
            continue
        fails.append("ThemeTokens 出现控件级命名：%s" % line.strip())

    for sub in SCAN_ROOTS:
        for dirpath, _dirnames, filenames in os.walk(os.path.join(SRC, sub)):
            for name in filenames:
                if name.lower() in THEME_FILES:
                    continue
                path = os.path.join(dirpath, name)
                rel = os.path.relpath(path, ROOT).replace("\\", "/")
                if rel in KNOWN_HEX_EXCEPTIONS:
                    continue
                for no, line in enumerate(read(path).splitlines(), 1):
                    stripped = line.strip()
                    if stripped.startswith("//") or stripped.startswith("*"):
                        continue
                    for m in HEX_LITERAL.finditer(line):
                        fails.append("%s:%d 裸颜色字面量 %s" % (rel, no, m.group(0)))

    if fails:
        for f in fails:
            print("FAIL " + f)
        print("theme_tokens: %d 处命中" % len(fails))
        return 1

    print("theme_tokens: ok（无控件名 token、无裸 hex）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
