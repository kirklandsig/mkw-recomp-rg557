"""Buffers the GPU reads in the game's own pages (runtime/gfx/vk/mem/vk_mem_inplace.c), the whole file over a model of the
write watch, the submit's copy and the GPU's fences:

- before a submission is handed over, every page it reads in place is protected, whoever opened it meanwhile; from then on the
  game's first write into one waits for the submission, and one beside it does not (MKW_FENCE_EARLY, RG557, 29/12/2026:
  buildings at the camera for one frame).
- a small buffer the game rewrites is the copy's and is not marked; a large one is, whatever the game does with it.
- of a large buffer only what was written since the last submission leaves the CPU's caches, once a submission.

Usage: uv run pytest tests/runtime/gfx/vk/mem/test_vk_mem_inplace.py
"""

from __future__ import annotations

from pathlib import Path

import pytest

import srccut

ROOT = Path(__file__).resolve().parents[5]
SOURCE = ROOT / "runtime/gfx/vk/mem/vk_mem_inplace.c"

HARNESS = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int PlatMutex;
#define PLAT_MUTEX_INIT 0
#define RT_ADDRESS_LIMIT (1ull << 32)
#define MAX_RANGE (256u << 10)
#define RT_KNOB_ON(v) ((v) == 1)
#define rt_fatal(...) abort()
static void plat_mutex_lock(PlatMutex *m) { (void)m; }
static void plat_mutex_unlock(PlatMutex *m) { (void)m; }
static void plat_mutex_unlock_shared(PlatMutex *m) { (void)m; }
static void *plat_mem_alloc_lazy(size_t n) { return calloc(1, n); }
static int rt_knob(const char *name, const char *def) { (void)name; return atoi(def); }
static PlatMutex gen_lock;
static void gen_lock_s(void) {}

static uint64_t fence;
static int zc_nc = 1, uncached, gpus, mem_fence_early = 1;
static uint32_t gens[1 << 20], gen_now = 1;   // per page
static void (*before)(uint64_t addr);
static uint64_t vk_exec_recording_fence(void) { return fence; }
static uint64_t done;
static uint64_t vk_sync_fence_done(void) { return done; }
static uint32_t vk_texture_epoch(void) { return (uint32_t)fence; }
static int vk_mem_zero_copy(void) { return 1; }
static int usnap_uncached(uint64_t a, uint64_t n) { (void)a, (void)n; return uncached; }
static int usnap_gpu_wrote(uint64_t a, uint64_t n) { (void)a, (void)n; return gpus; }
static uint32_t *gen_slot(uint64_t p, int create) { (void)create; return &gens[p >> 12]; }
static int vk_mem_changed_snap(uint64_t a, uint64_t n, uint32_t since, uint32_t ep, uint32_t *now) {
    int c = 0;
    (void)ep;
    for (uint64_t p = a & ~0xfffull; p < a + n; p += 4096) c |= gens[p >> 12] > since;
    *now = gen_now;
    return c;
}
static void zc_clean(uint64_t lo, uint64_t hi, uint64_t f) {
    (void)f;
    printf("clean %llx-%llx ", (unsigned long long)lo, (unsigned long long)hi);
}
static void mem_early_write_wait(uint64_t f) { printf("wait %llu ", (unsigned long long)f); }
static void plat_ww_guard(uint64_t a, uint64_t n) { printf("guard %llx+%llx ", (unsigned long long)a, (unsigned long long)n); }
static void plat_ww_before(void (*fn)(uint64_t addr)) { before = fn; }
void vk_mem_in_place(uint64_t addr, uint64_t n);
void vk_mem_in_place_guard(uint64_t fence);

#include "inplace.inc"

int main(int argc, char **argv) {
    // f N: submission N records; e N: it is about to be handed over; c 0|1: the buffers lie in an uncached pool; p 0|1: the
    // GPU writes them itself; o 0|1: early fences; d N: the GPU finished N; u ADDR SIZE: a draw reads it; w ADDR: the game writes there; g ADDR: a page written, as the watch reports it
    for (int i = 1; i + 1 < argc; i += 2) {
        const uint64_t v = strtoull(argv[i + 1], NULL, 16);
        switch (argv[i][0]) {
        case 'f': fence = v; break;
        case 'e': vk_mem_in_place_guard(v); break;
        case 'o': mem_fence_early = (int)v; break;
        case 'p': gpus = (int)v; break;
        case 'd': done = v; break;
        case 'r':   // N frames, S submissions apart: read as before, handed over, written
            for (uint64_t k = 0, s = strtoull(argv[++i + 1], NULL, 16); k < v; k++)
                done = fence, fence += s, vk_mem_in_place(0x10f00, 0x200), vk_mem_in_place_guard(fence), before(0x10000);
            break;
        case 'c': uncached = (int)v; break;
        case 'u': vk_mem_in_place(v, strtoull(argv[i + 2], NULL, 16)), i++; break;
        case 'w': if (before) before(v); break;
        case 'g': gens[v >> 12] = ++gen_now; break;
        }
    }
    return 0;
}
"""


@pytest.fixture(scope="module")
def exe(tmp_path_factory: pytest.TempPathFactory) -> Path:
    text = "".join(ln for ln in SOURCE.read_text(encoding="utf-8").splitlines(True) if not ln.startswith("#include"))
    return srccut.build(tmp_path_factory.mktemp("inplace"), HARNESS, {"inplace.inc": text})


@pytest.mark.parametrize(
    ("steps", "says"),
    [
        ("f 5 u 10100 80 e 5 w 10140", "guard 10100+80 wait 5"),  # into what submission 5 reads
        ("f 5 u 10100 80 e 5 w 10200", "guard 10100+80 wait 5"),  # the same page: open once, any byte of it may follow
        ("f 5 u 10100 80 e 5 w 11000", "guard 10100+80"),  # the next page
        ("f 5 u 10f80 100 e 5 w 11000", "guard 10f80+100 wait 5"),  # a buffer over two
        ("f 5 u 10100 80 e 5 f 6 u 10300 80 e 6 w 10340", "guard 10100+80 guard 10300+80 wait 6"),  # the newest reader
        ("f 5 u 10100 80 w 10140 e 5", "guard 10100+80"),  # still being recorded: the game writes as it likes, and is stopped after
        ("f 5 u 10100 80 e 5 f 6 e 6 w 10140", "guard 10100+80 wait 5"),  # each once; an older reader still counts
        ("o 0 f 5 u 10100 80 e 5", ""),  # the game waits for the GPU itself
        ("f 5 c 1 u 10100 80 e 5 w 10140", ""),  # a pool the CPU does not cache: the submit's copy
        ("f 5 u 10100 80 e 5 d 5 w 10140", "guard 10100+80"),  # finished
        ("f 5 p 1 u 10100 80 e 5 w 10140", "guard 10100+80 wait 5"),  # its own small one all the same
        ("f 5 p 1 u 100000 41000 e 5 w 140000", "clean 100000-141000 guard 100000+41000 wait 5"),  # a large one all the same
        ("f 5 u 100000 41000 e 5 w 140000", "clean 100000-141000 guard 100000+41000 wait 5"),  # larger than the copy takes
        ("f 5 u 100000 41000 u 100000 41000 e 5", "clean 100000-141000 guard 100000+41000"),  # once a submission
        ("f 5 u 100000 41000 e 5 f 6 u 100000 41000 e 6 w 100000",
         "clean 100000-141000 guard 100000+41000 guard 100000+41000 wait 6"),  # nothing written: nothing to clean
        ("f 5 u 100000 41000 g 103000 g 104000 g 110000 f 6 u 100000 41000",
         "clean 100000-141000 clean 103000-105000 clean 110000-111000"),
    ],
)  # fmt: skip
def test_reads_in_place(exe: Path, steps: str, says: str) -> None:
    r = srccut.run(exe, *steps.split())
    assert r.returncode == 0, r.stderr
    assert r.stdout.split() == says.split()


def test_a_page_the_game_writes_every_frame(exe: Path) -> None:
    def waits(own: int, apart: str) -> list[str]:
        return srccut.run(exe, *f"f 5 p {own} u 20000 80 e 5 r 28 {apart}".split()).stdout.split()

    assert waits(1, "5").count("wait") == 16
    assert waits(1, "5")[-2:] == ["guard", "11000+1000"]  # its other page stays held, whole
    assert waits(1, "41").count("wait") == 40  # now and then: always
    assert waits(0, "5").count("wait") == 40  # the game's own: always
