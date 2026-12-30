"""A GPU write into the snapshot of uniforms whose position the walk stamped ahead (runtime/gfx/vk/mem/vk_usnap.c
vk_usnap_drop_pos and drop_apply, MKW_PLAN_DROP, #1294): recording that write still changes the generation, or a draw
after it with the bindings of the one before would keep the copy's old data. The first position stays the lowest, and
a later write into the same bytes changes nothing. Only the bytes written lose their copy (dropped): the ranges are merged
where they touch, and a block beside them, read from the game's memory instead, showed the next frame's values.

What the GPU writes in flight is cut out of the merged ranges, and the rest keeps its copy (regions_add).

Usage: uv run pytest tests/runtime/gfx/vk/mem/test_vk_usnap_drop.py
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

#define ALIGN 256u
typedef struct { uint64_t lo, hi, off, drop_at; int32_t drops; } Reg;
typedef struct { uint64_t lo, hi, pos; int32_t next; } Drop;
typedef struct { uint64_t lo, hi, fence; } Wrote;
#define DROPS 3
#define DROP_ALL (-1)
static Drop drops[DROPS];
static int ndrops, drop_lock;
static void plat_mutex_lock(int *l) { if (++*l != 1) exit(3); }
static void plat_mutex_unlock(int *l) { --*l; }
static Reg regs[] = {{0x1000, 0x1100, 0, UINT64_MAX}, {0x2000, 0x2100, 0, UINT64_MAX}};
static Wrote wrote[64];
static struct { int mode, on, nreg, nwr, cwr; Reg *reg; Wrote *wr; uint64_t gen, drops, fence; } U = {
    .mode = 1, .on = 1, .nreg = 2, .cwr = 64, .reg = regs, .wr = wrote};
static uint64_t drops_here;
static void *grow(void *p, int *cap, size_t size) { if (p == wrote) return p; *cap += 8; return realloc(p, (size_t)*cap * size); }
static int first_above(uint64_t addr) {
    int i = 0;
    while (i < U.nreg && U.reg[i].hi <= addr) i++;
    return i;
}
static uint64_t pos_now;
static uint64_t vk_exec_op_pos(void) { return pos_now; }
static void p2_join(void) {}
#include "cut.c"
static void owns(int argc, char **argv) {   // "s@LO+N:POS": the walk stamps a write; "w": recorded; "q": the GPU's own at POS?
    for (int i = 2; i < argc; i++) {
        unsigned long long lo, n, pos;
        if (sscanf(argv[i] + 1, "@%llx+%llx:%llu", &lo, &n, &pos) != 3) exit(4);
        if (*argv[i] == 's') vk_usnap_drop_pos(lo, n, pos);
        else if (*argv[i] == 'w') drop_apply(lo, n, pos);
        else pos_now = pos, printf("%s ", usnap_gpu_wrote(lo, n) ? "gpu" : "game");
    }
    puts("");
}
static void bytes(int argc, char **argv) {   // "w@LO+N:POS" a write into the first region; "b@LO+N:POS": a binding there
    for (int i = 2; i < argc; i++) {
        unsigned long long lo, n, pos;
        if (sscanf(argv[i] + 1, "@%llx+%llx:%llu", &lo, &n, &pos) != 3) exit(4);
        if (*argv[i] == 'w') drop_apply(lo, n, pos);
        else printf("%s ", dropped(&regs[0], lo, lo + n, pos) ? "live" : "copy");
    }
    puts("");
}
static void cuts(int argc, char **argv) {   // the region LO-HI beside writes in flight, each LO-HI
    unsigned long long lo, hi, a, b;
    if (sscanf(argv[2], "%llx-%llx", &lo, &hi) != 2) exit(4);
    for (int i = 3; i < argc && sscanf(argv[i], "%llx-%llx", &a, &b) == 2; i++) wrote[U.nwr++] = (Wrote){a, b, 1};
    Reg *r = NULL;
    int n = 0, cap = 0;
    uint64_t off = 0, left = regions_add(&r, &n, &cap, &off, lo, hi);
    for (int i = 0; i < n; i++) printf("%llx-%llx@%llx ", (unsigned long long)r[i].lo, (unsigned long long)r[i].hi, (unsigned long long)r[i].off);
    printf("cut %llu\n", (unsigned long long)left);
}
int main(int argc, char **argv) {   // "sPOS": the walk stamps a write at POS into the first region; "wPOS": recorded
    if (argc > 1 && !strcmp(argv[1], "bytes")) return bytes(argc, argv), 0;
    if (argc > 1 && !strcmp(argv[1], "owns")) return owns(argc, argv), 0;
    if (argc > 1 && !strcmp(argv[1], "cuts")) return cuts(argc, argv), 0;
    for (int i = 1; i < argc; i++) {
        uint64_t pos = strtoull(argv[i] + 1, NULL, 0);
        if (*argv[i] == 's') vk_usnap_drop_pos(0x1080, 16, pos);
        else drop_apply(0x1080, 16, pos);
        printf("%llu:%llu ", (unsigned long long)regs[0].drop_at, (unsigned long long)U.gen);
    }
    printf("%s\n", regs[1].drop_at == UINT64_MAX ? "other kept" : "other dropped");
    return 0;
}
"""


@pytest.fixture(scope="module")
def exe(tmp_path_factory: pytest.TempPathFactory) -> Path:
    heads = (
        "static int dropped(",
        "static int drop_note(",
        "static int wr_first(",
        "static uint64_t regions_add(",
        "static void drop_apply(uint64_t addr, uint64_t n, uint64_t pos) {",
        "void vk_usnap_drop_pos(",
        "int usnap_gpu_wrote(",
    )
    cut = "".join(srccut.function(SOURCE, h) for h in heads)
    return srccut.build(tmp_path_factory.mktemp("usnap_drop"), HARNESS, {"cut.c": cut})


@pytest.mark.parametrize(
    ("steps", "says"),
    [
        (("w7",), "7:1 other kept"),  # no stamp: as before the walk's
        (("s7", "w7"), "7:0 7:1 other kept"),  # stamped ahead: the write still changes the generation
        (("s7", "s9", "w7", "w9"), "7:0 7:0 7:1 7:1 other kept"),  # the second write finds the copy dropped already
        (("s9", "w7"), "9:0 7:1 other kept"),
    ],
)
def test_the_write_changes_the_generation_once(exe: Path, steps: tuple[str, ...], says: str) -> None:
    assert srccut.run(exe, *steps).stdout.strip() == says


@pytest.mark.parametrize(
    ("steps", "says"),
    [
        # a write of 0x10 bytes: the blocks before and after it keep the copy, one that holds some of them does not
        (("w@1080+10:5", "b@1000+80:9", "b@1090+70:9", "b@1080+10:9", "b@1000+100:9"), "copy copy live live"),
        (("w@1080+10:5", "b@1080+10:4", "b@1080+10:5"), "copy live"),  # what comes before the write reads the copy
        (("w@1080+10:5", "w@1080+10:3", "b@1080+10:4"), "live"),  # recorded later, but earlier in the frame
        (("w@1080+10:5", "w@10a0+10:7", "b@10a0+10:6", "b@10a0+10:7", "b@1080+10:6"), "copy live live"),
        # more writes than the list holds: the whole region, as before
        (("w@1000+4:5", "w@1010+4:5", "w@1020+4:5", "w@1030+4:5", "b@1080+10:9", "b@1080+10:4"), "live copy"),
    ],
)
def test_only_the_bytes_written_lose_their_copy(exe: Path, steps: tuple[str, ...], says: str) -> None:
    assert srccut.run(exe, "bytes", *steps).stdout.strip() == says


@pytest.mark.parametrize(
    ("ranges", "says"),
    [
        (("1000-2000",), "1000-2000@0 cut 0"),
        (("1000-2000", "800-1000", "2000-2100"), "1000-2000@0 cut 0"),  # beside it
        (("1000-2000", "1400-1410"), "1000-1400@0 1500-2000@400 cut 1"),  # the rest begins at a multiple of 256
        (("1000-2000", "0-1080", "1300-1500", "1f00-3000"), "1100-1300@0 1500-1f00@200 cut 3"),
        (("1000-2000", "1000-2000"), "cut 1"),
    ],
)
def test_writes_in_flight_are_cut_out(exe: Path, ranges: tuple[str, ...], says: str) -> None:
    assert srccut.run(exe, "cuts", *ranges).stdout.strip() == says


@pytest.mark.parametrize(
    ("steps", "says"),
    [
        (("q@5000+10:9",), "game"),
        (("w@5000+10:5", "q@5008+10:9", "q@5010+10:9", "q@4ff0+10:9"), "gpu game game"),  # by the byte, in no copy too
        (("s@1080+10:5", "q@1000+100:4", "q@1000+100:5", "q@1000+80:5"), "game gpu game"),  # stamped, not recorded yet
    ],
)
def test_what_the_gpu_writes_itself(exe: Path, steps: tuple[str, ...], says: str) -> None:
    assert srccut.run(exe, "owns", *steps).stdout.strip() == says
