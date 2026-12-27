# /// script
# dependencies = ["pillow"]
# ///
"""One sheet of several pictures, each with its name: flight thumbnails every STEP frames, or any files side by side.

Why: 32 sheets of a day (26/12/2026) were made by hand with magick and PIL to compare captures; this took only f*.png.

Usage: uv run tools/imagen/sheet.py OUT.png STEP DIR...                    flight thumbnails (f<frame>.png), every STEP-th
       uv run tools/imagen/sheet.py OUT.png --files A.png B.png... [--crop WxH+X+Y] [--width W] [--cols N]
       (--crop: that part of each picture; --width: of each cell, 640; --cols: 2)
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

from PIL import Image, ImageDraw

LABEL = 14


def labels(files: list[Path]) -> list[str]:
    """Each file's name, with its folder when two are called the same."""
    names = [f.name for f in files]
    return [f"{f.parent.name}/{f.name}" if names.count(f.name) > 1 else f.name for f in files]


def sheet(cells: list[tuple[str, Path]], cols: int, width: int, height: int | None = None,
          crop: tuple[int, int, int, int] | None = None) -> Image.Image:  # fmt: skip
    pics = []
    for name, path in cells:
        im = Image.open(path).convert("RGB")
        if crop:
            w, h, x, y = crop
            im = im.crop((x, y, x + w, y + h))
        pics.append((name, im.resize((width, height or max(1, round(im.height * width / im.width))))))
    cols = min(cols, len(pics))
    rows = [pics[i : i + cols] for i in range(0, len(pics), cols)]
    tall = [max(im.height for _, im in row) + LABEL for row in rows]
    out = Image.new("RGB", (cols * width, sum(tall)), "black")
    draw, y = ImageDraw.Draw(out), 0
    for row, h in zip(rows, tall):
        for i, (name, im) in enumerate(row):
            draw.text((i * width + 2, y), name, fill="yellow")
            out.paste(im, (i * width, y + LABEL))
        y += h
    return out


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("out", type=Path)
    ap.add_argument("rest", nargs="*", help="STEP DIR... (flight thumbnails)")
    ap.add_argument("--files", nargs="+", type=Path)
    ap.add_argument("--crop", help="WxH+X+Y")
    ap.add_argument("--width", type=int, default=640)
    ap.add_argument("--cols", type=int, default=2)
    a = ap.parse_args()
    if a.files:
        m = re.fullmatch(r"(\d+)x(\d+)\+(\d+)\+(\d+)", a.crop) if a.crop else None
        if a.crop and not m:
            sys.exit(f"--crop {a.crop}: not WxH+X+Y")
        w, h, x, y = (int(g) for g in m.groups()) if m else (0, 0, 0, 0)
        sheet(list(zip(labels(a.files), a.files)), a.cols, a.width, crop=(w, h, x, y) if m else None).save(a.out)
        print(len(a.files), "pictures:", a.out)
        return
    if len(a.rest) < 2 or not a.rest[0].isdigit():
        ap.error("either STEP DIR... or --files")
    seen: dict[int, Path] = {}
    for d in a.rest[1:]:
        for p in Path(d).rglob("f*.png"):
            if p.stem[1:].isdigit():
                seen.setdefault(int(p.stem[1:]), p)
    frames = [f for f in sorted(seen) if f % int(a.rest[0]) == 0]
    if not frames:
        sys.exit("no thumbnails there")
    sheet([(str(f), seen[f]) for f in frames], 8, 320, 180).save(a.out)
    print(len(frames), "frames", frames[0], frames[-1])


if __name__ == "__main__":
    main()
