#!/usr/bin/env python3
"""Export or diff the hook surface of the test-hook sources.

The hook layer is split across several translation units; every probe script in
the crew addresses hooks by request-file name and reads result files by field
label.  Both must survive a refactor byte-for-byte, so this script derives a
baseline from the pre-split tree and later proves the split changed nothing.

  --emit  writes the baseline (hook names in first-appearance order, field
          labels, per-file counts)
  --check diffs a tree against a baseline; any difference exits 1

Only string literals are inspected, so a name mentioned in a comment does not
count as a hook.
"""
from __future__ import annotations

import argparse
import io
import json
import os
import re
import sys

HOOK_RE = re.compile(r"sr_test_[A-Za-z0-9_]+")
LABEL_RE = re.compile(r"[A-Za-z_][A-Za-z0-9_]*=")
STRING_RE = re.compile(r'"((?:[^"\\]|\\.)*)"')
KEYWORDS = {"="}


def literals(path: str) -> list[str]:
    text = io.open(path, encoding="utf-8", errors="replace").read()
    out = []
    for raw in STRING_RE.findall(text):
        try:
            out.append(raw.encode("utf-8").decode("unicode_escape"))
        except (UnicodeDecodeError, ValueError):
            out.append(raw)
    return out


def scan(paths: list[str]) -> dict:
    hooks: list[str] = []
    labels: list[str] = []
    files: dict[str, int] = {}
    for path in sorted(paths):
        seen_here = 0
        for lit in literals(path):
            for name in HOOK_RE.findall(lit):
                if name not in hooks:
                    hooks.append(name)
                seen_here += 1
            for label in LABEL_RE.findall(lit):
                if label not in KEYWORDS and label not in labels:
                    labels.append(label)
        files[os.path.basename(path)] = seen_here
    return {"hooks": hooks, "labels": labels, "hook_mentions": files}


def collect(args: list[str]) -> list[str]:
    out: list[str] = []
    for arg in args:
        if os.path.isdir(arg):
            for root, _dirs, names in os.walk(arg):
                out.extend(os.path.join(root, n) for n in names
                           if n.endswith((".cpp", ".h", ".hpp", ".inc")))
        else:
            out.append(arg)
    return out


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("paths", nargs="+", help="hook sources or directories")
    ap.add_argument("--emit", metavar="JSON", help="write the baseline here")
    ap.add_argument("--check", metavar="JSON", help="diff against this baseline")
    ap.add_argument("--ignore-order", action="store_true",
                    help="compare hook names as sets (sources split across files)")
    args = ap.parse_args()

    current = scan(collect(args.paths))

    if args.emit:
        io.open(args.emit, "w", encoding="utf-8", newline="\n").write(
            json.dumps(current, ensure_ascii=False, indent=1) + "\n")
        print(f"HOOK-BASELINE hooks={len(current['hooks'])} "
              f"labels={len(current['labels'])} files={len(current['hook_mentions'])}")
        return 0

    if not args.check:
        ap.error("one of --emit or --check is required")

    base = json.loads(io.open(args.check, encoding="utf-8").read())
    problems = 0

    for key in ("hooks", "labels"):
        want, have = base[key], current[key]
        missing = [x for x in want if x not in have]
        added = [x for x in have if x not in want]
        if missing or added:
            problems += 1
            print(f"HOOK-DIFF {key} missing={len(missing)} added={len(added)}")
            for x in missing[:20]:
                print(f"HOOK-DIFF-{key}-MISSING {x}")
            for x in added[:20]:
                print(f"HOOK-DIFF-{key}-ADDED {x}")

    if not args.ignore_order and base["hooks"] != current["hooks"] and not problems:
        problems += 1
        print("HOOK-DIFF hooks order changed (set equal, sequence differs)")

    print(f"HOOK-CHECK hooks={len(current['hooks'])} labels={len(current['labels'])} "
          f"problems={problems}")
    print("VERDICT=" + ("OK" if problems == 0 else "DIFF"))
    return 0 if problems == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
