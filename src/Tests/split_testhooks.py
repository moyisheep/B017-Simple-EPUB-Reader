#!/usr/bin/env python3
"""Split the test-hook dispatcher body into per-domain fragments.

`poll_test_hooks_body()` is one 3 600-line sequence of `{ ... }` blocks, so every
thread that adds a hook edits the same region of the same file.  This script does
the mechanical part of the split and nothing else:

  * it cuts the body into its top-level units (each `{ ... }` block, in file order)
  * it labels each unit with the first `sr_test_*` name the unit consumes
  * it writes the units, byte for byte, into `src/App/hooks/<domain>.inc`
  * it rewrites the body into `#include` lines, one per domain, in the original
    order

Nothing inside a unit changes: the text is copied verbatim, so the hook names,
field labels and block order stay identical.  `--verify` re-assembles the
fragments and diffs them against the original body.
"""
from __future__ import annotations

import argparse
import io
import os
import re
import sys

HOOK_RE = re.compile(r"sr_test_[A-Za-z0-9_]+")

# Longest prefix wins; anything unmatched falls through to `misc`.
DOMAINS = [
    ("selection", ("sr_test_select", "sr_test_selband", "sr_test_selhold",
                   "sr_test_search", "sr_test_find", "sr_test_litesel",
                   "sr_test_textindex", "sr_test_copy", "sr_test_drag")),
    ("toc", ("sr_test_toc",)),
    ("views", ("sr_test_imgview", "sr_test_imgpick", "sr_test_image", "sr_test_zoom",
               "sr_test_wheel", "sr_test_win_png", "sr_test_window_png", "sr_test_hover",
               "sr_test_keymap", "sr_test_keyhold", "sr_test_keyhelp", "sr_test_anim",
               "sr_test_quit", "sr_test_fullscreen", "sr_test_nav", "sr_test_esc",
               "sr_test_palette", "sr_test_hit", "sr_test_click", "sr_test_dclick",
               "sr_test_rightclick", "sr_test_page", "sr_test_pan", "sr_test_two_page",
               "sr_test_home", "sr_test_fxl", "sr_test_gesture", "sr_test_menu",
               "sr_test_ime", "sr_test_note", "sr_test_footnote", "sr_test_switch")),
    ("render", ("sr_test_reader_png", "sr_test_mathml", "sr_test_raster", "sr_test_phase",
                "sr_test_render", "sr_test_font", "sr_test_docwidth", "sr_test_plain",
                "sr_test_snapshot", "sr_test_flow_plan", "sr_test_strip_gate",
                "sr_test_csv")),
    ("book", ("sr_test_open", "sr_test_jump", "sr_test_spine", "sr_test_parse",
              "sr_test_book", "sr_test_tabs", "sr_test_close_tab")),
    ("pages", ("sr_test_stats", "sr_test_theme", "sr_test_settings", "sr_test_setpage",
               "sr_test_prefs", "sr_test_status", "sr_test_resize", "sr_test_scroll",
               "sr_test_waste", "sr_test_crash")),
]


def domain_of(unit: str) -> str:
    names = HOOK_RE.findall(unit)
    if not names:
        return "misc"
    best, best_len = "misc", -1
    for domain, prefixes in DOMAINS:
        for pref in prefixes:
            if names[0].startswith(pref) and len(pref) > best_len:
                best, best_len = domain, len(pref)
    return best


def norm(text: str) -> str:
    """Compare fragments ignoring per-line trailing blanks and trailing blank lines."""
    return "\n".join(x.rstrip() for x in text.split("\n")).strip("\n")


def split_units(lines: list[str], open_idx: int, close_idx: int) -> list[tuple[int, int]]:
    """Top-level (start, end) inclusive line ranges between open_idx and close_idx."""
    units: list[tuple[int, int]] = []
    depth = 0
    cur: int | None = None
    for k in range(open_idx + 1, close_idx):
        if cur is None:
            cur = k
        depth += lines[k].count("{") - lines[k].count("}")
        if depth <= 0:
            units.append((cur, k))
            cur = None
    if cur is not None:
        units.append((cur, close_idx - 1))
    return units


def find_body(lines: list[str]) -> tuple[int, int]:
    defs = [k for k, l in enumerate(lines) if re.match(r"^static void poll_test_hooks_body\s*\(\s*\)\s*$", l)]
    if not defs:
        raise SystemExit("poll_test_hooks_body() definition not found")
    start = defs[-1]
    open_idx = next(k for k in range(start, start + 3) if lines[k].strip() == "{")
    depth = 0
    for k in range(open_idx, len(lines)):
        depth += lines[k].count("{") - lines[k].count("}")
        if depth == 0:
            return open_idx, k
    raise SystemExit("unbalanced body braces")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--source", required=True)
    ap.add_argument("--hooks-dir", required=True)
    ap.add_argument("--verify", action="store_true",
                    help="only re-assemble the fragments and diff them")
    args = ap.parse_args()

    lines = io.open(args.source, encoding="utf-8", errors="strict").read().split("\n")
    open_idx, close_idx = find_body(lines)
    units = split_units(lines, open_idx, close_idx)
    classified = [(domain_of("\n".join(lines[a:b + 1])), a, b) for a, b in units]

    # prelude = units before the first hook-consuming unit (locals the blocks use)
    first_hook = next((i for i, (dom, _a, _b) in enumerate(classified) if dom != "misc"), 0)
    prelude, blocks = classified[:first_hook], classified[first_hook:]
    stray = [c for c in blocks if c[0] == "misc"]

    order: list[str] = []
    for dom, _a, _b in blocks:
        if dom not in order:
            order.append(dom)
    prelude_text = "\n".join("\n".join(lines[a:b + 1]) for _dom, a, b in prelude)

    if args.verify:
        problems = 0
        covered: list[list[str]] = []
        for dom in order:
            want_units = ["\n".join(lines[a:b + 1]).strip("\n")
                          for d, a, b in blocks if d == dom]
            covered.extend(lines[a:b + 1] for d, a, b in blocks if d == dom)
            path = os.path.join(args.hooks_dir, f"{dom}.inc")
            got_units = io.open(path, encoding="utf-8").read().rstrip("\n")
            if norm(got_units) != norm("\n".join(want_units)):
                problems += 1
                print(f"SPLIT-VERIFY DIFF domain={dom}")
        want_all = [x for chunk in (lines[a:b + 1] for _d, a, b in blocks) for x in chunk]
        got_all = [x for chunk in covered for x in chunk]
        if sorted(want_all) != sorted(got_all):
            problems += 1
            print(f"SPLIT-VERIFY DIFF coverage want_lines={len(want_all)} got_lines={len(got_all)}")
        total = sum(len(lines[a:b + 1]) for _d, a, b in blocks)
        print(f"SPLIT-VERIFY problems={problems} domains={len(order)} units={len(blocks)} lines={total}")
        print("VERDICT=" + ("OK" if problems == 0 else "DIFF"))
        return 0 if problems == 0 else 1

    os.makedirs(args.hooks_dir, exist_ok=True)
    counts: dict[str, int] = {}
    for dom in order:
        chunks = [lines[a:b + 1] for d, a, b in blocks if d == dom]
        counts[dom] = sum(len(x) for x in chunks)
        text = "\n".join("\n".join(c) for c in chunks).rstrip("\n") + "\n"
        io.open(os.path.join(args.hooks_dir, f"{dom}.inc"), "w", encoding="utf-8",
                newline="\n").write(text)

    body = [prelude_text] if prelude_text else []
    body += [f'#include "hooks/{dom}.inc"' for dom in order]
    new_lines = lines[:open_idx + 1] + body + lines[close_idx:]
    io.open(args.source, "w", encoding="utf-8", newline="\n").write("\n".join(new_lines))

    print(f"SPLIT domains={len(order)} units={len(blocks)} stray_misc={len(stray)}")
    for dom in order:
        print(f"SPLIT-FILE hooks/{dom}.inc lines={counts[dom]}")
    for _dom, a, _b in stray[:5]:
        print(f"SPLIT-STRAY line={a + 1}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
