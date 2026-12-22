#!/usr/bin/env python3
"""Move a commit's added hook blocks from TestHooks.cpp into the domain fragments.

After the dispatcher body was split into `src/App/hooks/*.inc`, any commit that
was written against the old single-file layout conflicts on TestHooks.cpp: its
new blocks belong in a fragment, not in the dispatcher.  This script does that
move mechanically:

  * read the commit's version of TestHooks.cpp (`git show <rev>:<path>`)
  * cut it into top-level units exactly like `split_testhooks.py`
  * keep the units whose hook request names are not already in the fragments
  * append them, in file order, to the fragment of their domain
  * print what moved, so `git checkout --ours src/App/TestHooks.cpp` can close
    the conflict on the dispatcher itself
"""
from __future__ import annotations

import argparse
import glob
import io
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import split_testhooks as sp


def existing_units(hooks_dir: str) -> set[str]:
    names: set[str] = set()
    for path in glob.glob(os.path.join(hooks_dir, "*.inc")):
        names.update(sp.HOOK_RE.findall(io.open(path, encoding="utf-8", errors="replace").read()))
    return names


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo", required=True)
    ap.add_argument("--rev", required=True, help="commit whose TestHooks.cpp is the source")
    ap.add_argument("--path", default="src/App/TestHooks.cpp")
    ap.add_argument("--hooks-dir", default="src/App/hooks")
    ap.add_argument("--apply", action="store_true")
    args = ap.parse_args()

    text = subprocess.run(["git", "-C", args.repo, "show", f"{args.rev}:{args.path}"],
                          capture_output=True, text=True, encoding="utf-8", errors="replace")
    if text.returncode != 0:
        print(f"HOOKDELTA git-show-failed {text.stderr.strip()[:200]}")
        return 1

    lines = text.stdout.split("\n")
    open_idx, close_idx = sp.find_body(lines)
    units = sp.split_units(lines, open_idx, close_idx)

    known = existing_units(os.path.join(args.repo, args.hooks_dir))
    moved: dict[str, list[str]] = {}
    for a, b in units:
        unit = "\n".join(lines[a:b + 1])
        names = set(sp.HOOK_RE.findall(unit))
        if not names or names & known:
            continue
        dom = sp.domain_of(unit)
        moved.setdefault(dom, []).append(unit)
        known |= names

    if not moved:
        print("HOOKDELTA nothing-new")
        return 0

    for dom, chunks in moved.items():
        path = os.path.join(args.repo, args.hooks_dir, f"{dom}.inc")
        text_out = "\n".join("\n".join(c for c in chunks))
        names = sorted({n for c in chunks for n in sp.HOOK_RE.findall(c)})
        print(f"HOOKDELTA domain={dom} blocks={len(chunks)} hooks={','.join(names)}")
        if args.apply:
            body = io.open(path, encoding="utf-8").read().rstrip("\n")
            io.open(path, "w", encoding="utf-8", newline="\n").write(
                body + "\n" + text_out.rstrip("\n") + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())
