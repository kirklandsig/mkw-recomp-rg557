#!/usr/bin/env python3
"""What was fixed after the version an issue's players were on: read before reproducing it.

Why: 26/12/2026, #537 took 24 minutes, two game runs and a worktree, and it was fixed since 0.1.26: its reporters were on
0.1.13 to 0.1.21, and the fix cited another issue (#598), so looking for pull requests that cite #537 found nothing.

Usage: uv run tools/github/fixed_since.py N [WORD...]
       The newest version named in issue N (its body and comments), then the changelog's entries of every later one, those
       with a WORD (or a word of the issue's title) first; and the fixes in main since the last release.
"""

from __future__ import annotations

from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
SEMVER = re.compile(r"\bv?(0\.\d+\.\d+)\b")
COMMON = {"with", "when", "after", "from", "that", "this", "game", "mario", "kart", "world", "issue", "crash", "crashes",
          "does", "have", "some", "only", "random", "please", "recomp", "linux", "windows"}  # fmt: skip


def key(v: str) -> tuple[int, ...]:
    return tuple(int(x) for x in v.split("."))


def sections(changelog: str) -> dict[str, list[str]]:
    """Each version's entries, a bullet with its continuation lines as one line."""
    out: dict[str, list[str]] = {}
    now: list[str] | None = None
    for line in changelog.splitlines():
        if m := re.match(r"## (\d+\.\d+\.\d+)", line):
            now = out.setdefault(m[1], [])
        elif now is not None and re.match(r"\s*- ", line):
            now.append(line.strip()[2:])
        elif now and line.startswith(" ") and line.strip():
            now[-1] += " " + line.strip()
        elif line.startswith("#"):
            continue
    return out


def newest(texts: list[str], known: set[str]) -> str | None:
    """The newest release named there: a player who still sees it after updating says so in a later comment."""
    named = {v for t in texts for v in SEMVER.findall(t) if v in known}
    return max(named, key=key) if named else None


def words(title: str, extra: list[str]) -> list[str]:
    own = [w for w in re.findall(r"[a-z]{4,}", title.lower()) if w not in COMMON]
    return [w.lower() for w in extra] or own


def split(entries: list[str], wanted: list[str]) -> tuple[list[str], list[str]]:
    hit = [e for e in entries if any(w in e.lower() for w in wanted)]
    return hit, [e for e in entries if e not in hit]


def main() -> None:
    if len(sys.argv) < 2 or not sys.argv[1].lstrip("#").isdigit():
        sys.exit(__doc__)
    sys.path.insert(0, str(Path(__file__).parent))
    from ghapi import rest

    n = sys.argv[1].lstrip("#")
    issue = rest(f"repos/{{owner}}/{{repo}}/issues/{n}")
    comments = rest(f"repos/{{owner}}/{{repo}}/issues/{n}/comments?per_page=100")
    ours = {"OWNER", "MEMBER", "COLLABORATOR"}   # we name versions to say where a fix is
    texts = [issue["title"], issue["body"] or ""] + [c["body"] for c in comments if c["author_association"] not in ours]
    log = sections((ROOT / "CHANGELOG.md").read_text(encoding="utf-8"))
    at = newest(texts, set(log))
    print(f"#{n} ({issue['state']}): {issue['title']}\nnewest version its players name: {at or 'none'}")
    if not at:
        return
    wanted = words(issue["title"], sys.argv[2:])
    print("words:", " ".join(wanted))
    for v in sorted((v for v in log if key(v) > key(at)), key=key):
        hit, rest_of = split(log[v], wanted)
        print(f"\n{v}: {len(log[v])} entries, {len(hit)} with a word")
        for e in hit:
            print("  *", e[:260])
        for e in rest_of:
            print("   ", e[:110])
    last = max(log, key=key)
    git = subprocess.run(["git", "log", "--format=%h %s", "--grep=^fix", f"v{last}..origin/main"], cwd=ROOT,
                         capture_output=True, text=True, check=False).stdout.splitlines()  # fmt: skip
    hit, _ = split(git, wanted)
    print(f"\nmain since {last}: {len(git)} fixes, {len(hit)} with a word")
    print("\n".join("  * " + e[:200] for e in hit))


if __name__ == "__main__":
    main()
