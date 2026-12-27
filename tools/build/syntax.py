#!/usr/bin/env python3
"""Checks runtime files with clang -fsyntax-only and their own flags, in a second or two, without a build.

Why: the check was written again in session after session (35 calls in 17 of them from 20 to 27/12/2026), each time with
its own reading of the flags; a full build to learn of a missing include takes minutes and every core.
A new file takes the flags of a neighbour of its folder. A header is checked through a .c that includes it. Run from a
worktree (scratchpad/wt-NAME), it checks that tree's files with the main checkout's flags.

Usage: uv run tools/build/syntax.py FILE...      (needs build/compile_commands.json, which build.py writes)
"""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import shlex
import subprocess
import sys

TREE = Path(__file__).resolve().parents[2]


def main_checkout(tree: Path) -> Path:
    """The checkout that holds build/: this one, or the one a worktree hangs from."""
    common = subprocess.run(["git", "rev-parse", "--path-format=absolute", "--git-common-dir"], cwd=tree, check=True,
                            capture_output=True, text=True).stdout.strip()  # fmt: skip
    return Path(common).parent


def flags(command: list[str], source: str, main: Path, tree: Path) -> list[str]:
    """A compile command without its input, output and dependency files, its include folders moved to tree."""
    out, skip = [], False
    for x in command:
        if skip or x in ("-o", "-MF", "-MT", "-MQ"):
            skip = not skip
        elif x not in ("-c", "-MD", "-MMD", source) and not x.endswith("ccache"):
            for sep in ("/", "\\"):   # on Windows the database may write either
                x = x.replace(f"{main.as_posix()}/runtime".replace("/", sep), f"{tree.as_posix()}/runtime".replace("/", sep))
            out.append(x)
    return out


def unit(file: str, known: dict[str, list[str]], tree: Path) -> tuple[str, list[str]] | None:
    """(file to compile, whose command to use): the file itself, a .c that includes a header, or a neighbour's flags."""
    if file in known:
        return file, known[file]
    if Path(file).suffix in (".h", ".hpp"):
        name = f'"{Path(file).name}"'
        for other in sorted(known, key=lambda k: Path(k).parent != Path(file).parent):   # its own folder first
            path = tree / other
            if path.is_file() and f"#include {name}" in path.read_text(encoding="utf-8", errors="replace"):
                return other, known[other]
        return None
    near = [k for k in known if Path(k).parent == Path(file).parent and Path(k).suffix == Path(file).suffix]
    return (file, known[near[0]]) if near else None


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("files", nargs="+", type=Path)
    a = ap.parse_args()
    main_tree = main_checkout(TREE)
    db = main_tree / "build/compile_commands.json"
    if not db.is_file():
        sys.exit(f"syntax: no {db}: tools/build/build.py writes it")
    known = {}
    for e in json.loads(db.read_text(encoding="utf-8")):
        path = Path(e["directory"], e["file"])
        if path.is_relative_to(main_tree):
            command = e.get("arguments") or shlex.split(e["command"])
            known[path.relative_to(main_tree).as_posix()] = flags(command, e["file"], main_tree, TREE)

    def check(file: Path) -> tuple[bool, str]:
        name = file.resolve().relative_to(TREE).as_posix()
        if not (found := unit(name, known, TREE)):
            return False, f"{name}: no command for it, nor for a file beside it"
        source, command = found
        r = subprocess.run([*command, "-fsyntax-only", str(TREE / source)], cwd=main_tree, capture_output=True, text=True, check=False)
        through = f" (through {source})" if source != name else ""
        return r.returncode == 0, f"{name}{through}: {'ok' if r.returncode == 0 else 'FAILED'}\n{r.stderr}".rstrip()

    with ThreadPoolExecutor() as pool:
        results = list(pool.map(check, a.files))
    print(*(text for _, text in results), sep="\n")
    return 0 if all(ok for ok, _ in results) else 1


if __name__ == "__main__":
    sys.exit(main())
