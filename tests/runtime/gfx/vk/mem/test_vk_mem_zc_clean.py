"""What the GPU is about to use leaves the CPU's caches (runtime/gfx/vk/mem/vk_mem_zc.c vk_mem_cpu_clean), cut from the
source with a resolve that notes the ranges it was asked to clean:

- all of a use, not only the page its first byte is in; once a submission, and only what an earlier use to the same end
  left; everything again in the next submission.
- every place that resolves one byte of a buffer and then gives the GPU more of it asks for the rest, or tells
  vk_mem_inplace.c that the GPU reads it in place.

Usage: uv run pytest tests/runtime/gfx/vk/mem/test_vk_mem_zc_clean.py
"""

from __future__ import annotations

import re
from pathlib import Path

import pytest

import srccut

ROOT = Path(__file__).resolve().parents[5]
SOURCE = ROOT / "runtime/gfx/vk/mem/vk_mem_zc.c"
EXEC = ROOT / "runtime/gfx/vk/exec"

HARNESS = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CLEAN_MAX (16ull << 20)
typedef struct { int unused; } VkMemSpan;
static int zc_nc = 1;
static uint64_t fence;
static uint64_t vk_exec_recording_fence(void) { return fence; }
static int vk_mem_resolve(uint64_t a, uint64_t n, VkMemSpan *s) {
    (void)s;
    printf("%llx+%llx ", (unsigned long long)a, (unsigned long long)n);
    return 1;
}

#include "clean.inc"

int main(int argc, char **argv) {   // NC [FENCE ADDR SIZE]...
    zc_nc = atoi(argv[1]);
    for (int i = 2; i + 2 < argc; i += 3) {
        fence = strtoull(argv[i], NULL, 0);
        vk_mem_cpu_clean(strtoull(argv[i + 1], NULL, 16), strtoull(argv[i + 2], NULL, 16));
    }
    return 0;
}
"""


@pytest.fixture(scope="module")
def exe(tmp_path_factory: pytest.TempPathFactory) -> Path:
    return srccut.build(tmp_path_factory.mktemp("zcclean"), HARNESS,
                        {"clean.inc": srccut.function(SOURCE, "void vk_mem_cpu_clean(")})  # fmt: skip


@pytest.mark.parametrize(
    ("args", "cleaned"),
    [
        ("1  5 10000 8000", "10000+8000"),  # the whole buffer
        (
            "1  5 10000 8000  5 10000 8000  5 14000 4000",
            "10000+8000",
        ),  # once a submission, and parts of it to its end
        ("1  5 14000 4000  5 10000 8000", "14000+4000 10000+4000"),  # what lies before an earlier use
        ("1  5 10000 8000  6 10000 8000", "10000+8000 10000+8000"),  # the next submission: the game wrote again
        ("1  0 10000 8000  0 10000 8000", "10000+8000 10000+8000"),  # outside a recording: every time
        ("1  5 10000 9000000", "10000+1000000"),  # a use with no end of its own: 16 MiB at most
        ("1  5 10000 1", ""),  # a byte: its resolve did it
        ("0  5 10000 8000", ""),  # a GPU that sees the CPU's caches
    ],
)
def test_what_is_cleaned(exe: Path, args: str, cleaned: str) -> None:
    r = srccut.run(exe, *args.split())
    assert r.returncode == 0, r.stderr
    assert r.stdout.strip() == cleaned


def test_a_one_byte_resolve_is_followed_by_the_rest() -> None:
    for name in ("vk_exec_bind.c", "vk_exec_cb.c", "vk_exec_ops.c", "vk_exec_xfer.c"):
        text = (EXEC / name).read_text(encoding="utf-8")
        for m in re.finditer(r"vk_mem_resolve\(([\w>.-]+), 1, &\w+\)", text):
            rest = text[m.end() : text.index("\n}\n", m.end())]
            asks = (f"vk_mem_cpu_clean({m[1]}, ", f"vk_mem_in_place({m[1]}, ", "indices_copied(OP_DRAW_IDX_IND, d, ")
            assert any(a in rest for a in asks), f"{name}: the rest of {m[1]} is not cleaned"
