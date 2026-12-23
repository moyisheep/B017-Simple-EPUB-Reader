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

3. 五套预设的 `text_muted`（ink3）必须等于 design-spec §20.4 的逐主题校准值，
   且对 `window_bg` 的对比度 ≥4.5:1——11–12 DIP 的页脚/快捷键/L4 是真文字，
   不适用「装饰线可低」的放宽。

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


# spec §20.4（三级灰守住 ≥4.5:1 的逐主题校准值）
INK3_SPEC = {
    "make_light": (110, 110, 110),
    "make_sepia": (107, 95, 77),
    "make_dark": (143, 143, 143),
    "make_green": (86, 97, 74),
    "make_contrast": (168, 168, 168),
}
PRESET_FUNC = re.compile(r"^ThemeTokens (make_\w+)\(\)", re.M)
RGB_FIELD = re.compile(r"t\.(\w+) = rgb\((\d+), (\d+), (\d+)\)")


def _lum(c):
    def channel(v):
        v = v / 255.0
        return v / 12.92 if v <= 0.03928 else ((v + 0.055) / 1.055) ** 2.4

    return 0.2126 * channel(c[0]) + 0.7152 * channel(c[1]) + 0.0722 * channel(c[2])


def _contrast(a, b):
    hi, lo = max(_lum(a), _lum(b)), min(_lum(a), _lum(b))
    return (hi + 0.05) / (lo + 0.05)


def check_ink3(src_cpp, fails):
    blocks = [(m.group(1), m.start()) for m in PRESET_FUNC.finditer(src_cpp)]
    for i, (name, start) in enumerate(blocks):
        end = blocks[i + 1][1] if i + 1 < len(blocks) else len(src_cpp)
        if name not in INK3_SPEC:
            continue
        fields = {m.group(1): (int(m.group(2)), int(m.group(3)), int(m.group(4)))
                  for m in RGB_FIELD.finditer(src_cpp[start:end])}
        muted = fields.get("text_muted")
        bg = fields.get("window_bg")
        if muted is None or bg is None:
            fails.append("Theme.cpp %s 缺 text_muted / window_bg" % name)
            continue
        if muted != INK3_SPEC[name]:
            fails.append("Theme.cpp %s text_muted=%s 期望 spec §20.4 的 %s"
                         % (name, muted, INK3_SPEC[name]))
        ratio = _contrast(muted, bg)
        if ratio < 4.5:
            fails.append("Theme.cpp %s ink3 对比度 %.2f < 4.5（bg=%s）" % (name, ratio, bg))
        print("%-14s ink3=%-16s vs bg=%-16s %.2f:1" % (name, muted, bg, ratio))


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

    check_ink3(read(os.path.join(SRC, "Core", "Theme.cpp")), fails)

    if fails:
        for f in fails:
            print("FAIL " + f)
        print("theme_tokens: %d 处命中" % len(fails))
        return 1

    print("theme_tokens: ok（无控件名 token、无裸 hex、ink3 逐套 ≥4.5:1）")
    return 0


if __name__ == "__main__":
    sys.exit(main())
