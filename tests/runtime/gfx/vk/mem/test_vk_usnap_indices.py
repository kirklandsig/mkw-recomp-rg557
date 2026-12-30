"""The indices an indexed draw reads (runtime/gfx/vk/mem/vk_usnap.c vk_usnap_indices): their size, for the submit's copy and
for the guard over the game's own pages (vk_mem_inplace.c). An indirect draw's comes from its arguments. Nearly all of the
scenery is drawn that way, and its index buffers were in neither (RG557, 29/12/2026).

Usage: uv run pytest tests/runtime/gfx/vk/mem/test_vk_usnap_indices.py
"""

from __future__ import annotations

from pathlib import Path

import pytest

import srccut

ROOT = Path(__file__).resolve().parents[5]
SOURCE = ROOT / "runtime/gfx/vk/mem/vk_usnap.c"

HARNESS = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { OP_DRAW_IDX, OP_DRAW_IDX_IND };
typedef struct { int32_t prim, itype, count, base_vertex, base_instance, instances; uint64_t ibuf; } p_draw_idx;
typedef struct { int32_t prim, itype; uint64_t ibuf, ind, count; int32_t max, stride; uint32_t snap[5]; int32_t snapped; } p_draw_idx_ind;
static uint32_t args[16];   // at 0x1000
static int nvn_gpu_only(uint64_t a) { return a >= 0x8000; }
static const void *nvn_pool_find(uint64_t a, uint64_t n) { return a >= 0x1000 && a + n <= 0x1000 + sizeof args ? args : NULL; }
static void mem_copy_out(void *dst, uint64_t a, uint64_t n) { memcpy(dst, (const uint8_t *)args + (a - 0x1000), n); }

#include "cut.inc"

int main(int argc, char **argv) {   // d ITYPE COUNT | i ITYPE IND MAX STRIDE [ARGS...] (MAX 0: no count buffer)
    uint64_t at = 0, n;
    const int t = atoi(argv[2]);
    if (*argv[1] == 'd') {
        const p_draw_idx d = {.itype = t, .count = atoi(argv[3]), .ibuf = 0x5000};
        n = vk_usnap_indices(OP_DRAW_IDX, &d, &at);
    } else {
        const int max = atoi(argv[4]);
        const p_draw_idx_ind d = {.itype = t, .ibuf = 0x5000, .ind = strtoull(argv[3], NULL, 16), .count = max ? 0x2000 : 0,
                                  .max = max, .stride = atoi(argv[5])};
        for (int i = 6; i < argc; i++) args[i - 6] = (uint32_t)strtoul(argv[i], NULL, 0);
        n = vk_usnap_indices(OP_DRAW_IDX_IND, &d, &at);
    }
    printf("%llx %llu", (unsigned long long)at, (unsigned long long)n);
    return 0;
}
"""


@pytest.fixture(scope="module")
def exe(tmp_path_factory: pytest.TempPathFactory) -> Path:
    cut = srccut.function(SOURCE, "uint64_t vk_usnap_indices(")
    return srccut.build(tmp_path_factory.mktemp("indices"), HARNESS, {"cut.inc": cut})


@pytest.mark.parametrize(
    ("draw", "size"),
    [
        ("d 0 30", 0),  # bytes: the replay widens them itself
        ("d 1 30", 60),
        ("d 2 30", 120),
        ("d 1 0", 0),
        ("d 7 30", 0),  # a type that is none
        ("i 1 1000 0 0 30 0 0", 60),  # one draw, its instances still to be written by the GPU
        ("i 2 1000 0 0 30 1 100", 520),  # from its first index
        ("i 1 1000 2 20 30 0 0 0 0 40 0 0", 80),  # two behind a count: the longer one
        ("i 1 1000 2 20 0 0 900 0 0 40 0 0", 80),  # one of them empty
        ("i 1 1000 0 0 0xffffffff 0 1", 8589934592),  # no wrap at 32 bits: the caller limits it
        ("i 1 1000 4 20 30 0 0", 0),  # arguments past their pool
        ("i 1 9000 0 0", 0),  # memory only the GPU has
        ("i -1 1000 0 0 30 0 0", 0),  # DrawArraysIndirect
    ],
)
def test_size(exe: Path, draw: str, size: int) -> None:
    r = srccut.run(exe, *draw.split())
    assert r.returncode == 0, r.stderr
    assert r.stdout.split() == ["5000", str(size)]
