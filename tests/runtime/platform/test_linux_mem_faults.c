// The write watch by faults (runtime/platform/linux_mem.c, built alone without userfaultfd), run by
// test_linux_mem_faults.py: what is asked before a write goes ahead, the pages that stay writable after faulting often,
// and the ranges the kernel writes. Prints "ok" last.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "platform.h"

static int held;   // one lock for all: none may be asked for with one held
int remaps;
static void hold(int on) {
    if (held == on) fprintf(stderr, "a lock %s\n", on ? "taken twice" : "let go twice"), abort();
    held = on;
}
void plat_mutex_lock(PlatMutex *m) { (void)m, hold(1); }
void plat_mutex_unlock(PlatMutex *m) { (void)m, hold(0); }
void plat_mutex_lock_shared(PlatMutex *m) { (void)m, hold(1); }
void plat_mutex_unlock_shared(PlatMutex *m) { (void)m, hold(0); }
void alt_stack(void) {}

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL: " __VA_ARGS__); putchar('\n'); } } while (0)

#define PG 0x1000ull
#define BASE 0x3000000000ull
#define NP 256ull

static uint64_t pages[NP], asked_at;
static int asked;
static void before(uint64_t addr) { asked++, asked_at = addr; }
static uint64_t scan(void) { return plat_mem_written(BASE, NP * PG, pages, NP, 1); }

// Writes, queries, traps, pages given back and shared anew, at random over 192 pages: every byte stays, and every page
// written since the last query is reported, however the windows were mapped again meanwhile (wf_mend).
static void random_run(void) {
    enum { FROM = 64, N = 192 };
    static uint8_t want[N], dirty[N], guarded[N];
    volatile uint8_t *b = (volatile uint8_t *)(uintptr_t)(BASE + FROM * PG);
    PlatShared s[2];
    const char *why = "";
    CHECK(plat_shared_open(N * PG, &s[0], &why) && plat_shared_open(N * PG, &s[1], &why), "%s", why);
    plat_ww_before(before), scan();
    for (int i = 0; i < N; i++) want[i] = b[i * PG];
    uint32_t r = 12345;
    for (int step = 0; step < 60000 && !failures; step++) {
        r = r * 1103515245u + 12345u;
        const uint64_t p = (r >> 8) % N, op = (r >> 20) % 256, n = 1 + (r >> 28) % 8, k = p + n <= N ? n : N - p;
        const uint64_t at = BASE + (FROM + p) * PG;
        if (op < 190) {
            asked = 0;
            b[p * PG] = want[p] = (uint8_t)step, dirty[p] = 1;
            CHECK(asked || !guarded[p], "step %d: page %d was written unasked after the guard", step, (int)p);
            guarded[p] = 0;
        } else if (op < 200) {   // about to be read by the GPU
            plat_ww_guard(at, k * PG);
            memset(guarded + p, 1, k);
        } else if (op < 240) {
            const uint64_t got = plat_mem_written(BASE + FROM * PG, N * PG, pages, NP, 1);
            uint8_t seen[N] = {0};
            for (uint64_t i = 0; i < got; i++) seen[(pages[i] - BASE) / PG - FROM] = 1;
            for (int i = 0; i < N; i++) CHECK(seen[i] || !dirty[i], "step %d: page %d was written and is not reported", step, i);
            memset(dirty, 0, sizeof dirty);
        } else if (op < 248) {   // a trap of memory.c, a guard under it or not, and its release
            plat_mem_protect(at, k * PG, op & 1 ? PLAT_PROT_NONE : PLAT_PROT_READ);
            if (op & 2) plat_ww_guard(at, k * PG), memset(guarded + p, 1, k);
            plat_mem_protect(at, k * PG, PLAT_PROT_RW);
        } else if (op < 252) {   // given back
            plat_mem_decommit(at, k * PG), plat_mem_commit(at, k * PG);
            memset(want + p, 0, k), memset(dirty + p, 0, k), memset(guarded + p, 0, k);
        } else {
            plat_mem_protect(at, k * PG, PLAT_PROT_READ);
            memcpy(s[op & 1].map + p * PG, (const void *)(uintptr_t)at, k * PG);
            if (plat_mem_share(at, k * PG, &s[op & 1], p * PG) != 1) CHECK(0, "step %d: not shared", step);
            memset(dirty + p, 0, k);   // the caller stamps them
        }
    }
    for (int i = 0; i < N; i++) CHECK(b[i * PG] == want[i], "page %d holds %d, not %d", i, b[i * PG], want[i]);
    CHECK(remaps > 100, "only %d runs were mapped again", remaps);
}

int main(void) {
    if (!plat_mem_reserve(BASE, NP * PG, 1) || !plat_mem_commit(BASE, NP * PG)) return puts("no reservation here"), 1;
    plat_ww_signal();
    if (!plat_ww_faults() || scan() == UINT64_MAX) return puts("no write watch by faults here"), 1;
    volatile uint8_t *b = (volatile uint8_t *)(uintptr_t)BASE;
    plat_ww_before(before);

    // asked once a page and scan
    b[3 * PG + 0x123] = 1, b[3 * PG + 0x200] = 1;
    CHECK(asked == 1 && asked_at == BASE + 3 * PG, "asked %d times, at %#llx", asked, (unsigned long long)asked_at);
    CHECK(scan() == 1 && pages[0] == BASE + 3 * PG, "the written page is not reported");

    // a page that keeps faulting stays writable: nobody is asked any more
    for (int i = 0; i < 8; i++) b[5 * PG] = (uint8_t)i, scan();
    asked = 0, b[5 * PG] = 9;
    CHECK(!asked, "a page written before every scan still faults");

    // until it is guarded: every write to a guarded page is asked about, and the one before the guard still reported
    for (int i = 0; i < 20; i++) {
        b[5 * PG] = 10, plat_ww_guard(BASE + 5 * PG, PG);
        asked = 0, b[5 * PG] = 11;
        CHECK(asked == 1, "round %d: a guarded page was written unasked", i);
    }
    b[7 * PG] = 1, plat_ww_guard(BASE + 5 * PG, 4 * PG);
    CHECK(scan() == 2 && pages[0] == BASE + 5 * PG && pages[1] == BASE + 7 * PG, "a guard hides a write from the next scan");
    CHECK(scan() == 0, "a guarded page is reported twice");

    // a guard over a page a trap of memory.c holds (what the GPU writes, until the game touches it): it counts from its release on
    b[8 * PG] = 1, asked = 0;
    plat_mem_protect(BASE + 8 * PG, PG, PLAT_PROT_NONE), plat_ww_guard(BASE + 8 * PG, PG), plat_mem_protect(BASE + 8 * PG, PG, PLAT_PROT_RW);
    b[8 * PG] = 2;
    CHECK(asked == 1, "a page guarded under a trap was written unasked");
    CHECK(scan() == 1 && pages[0] == BASE + 8 * PG, "its write is not reported");

    // the kernel writes pages 10 and 11: they stay open, the others do not
    plat_ww_hold(BASE + 10 * PG, 2 * PG, 1), asked = 0;
    plat_ww_dirty(BASE + 10 * PG, 2 * PG);
    CHECK(asked == 2 && asked_at == BASE + 11 * PG, "asked %d times before the kernel's write", asked);
    b[9 * PG] = 1, b[12 * PG] = 1, scan();
    asked = 0, b[10 * PG] = 1, b[11 * PG] = 1;
    CHECK(!asked, "a page the kernel is writing was protected");
    plat_ww_guard(BASE + 8 * PG, 6 * PG), b[10 * PG] = 1;
    CHECK(!asked && plat_ww_held(BASE + 11 * PG, BASE + 12 * PG) && !plat_ww_held(BASE + 12 * PG, BASE + 13 * PG), "or guarded");
    b[9 * PG] = 2, b[12 * PG] = 2;
    CHECK(asked == 2, "the pages beside it were not");
    plat_ww_hold(BASE + 10 * PG, 2 * PG, 0), scan();
    asked = 0, b[10 * PG] = 2;
    CHECK(asked == 1, "the page is not protected again afterwards");

    // more ranges than are kept: none is protected until the rest is done
    for (uint64_t i = 0; i < 70; i++) plat_ww_hold(0x1000000000ull + i * PG, PG, 1);
    b[20 * PG] = 1, scan(), asked = 0, b[20 * PG] = 2;
    CHECK(!asked, "a page was protected with ranges lost");
    for (uint64_t i = 0; i < 70; i++) plat_ww_hold(0x1000000000ull + i * PG, PG, 0);
    scan(), asked = 0, b[20 * PG] = 3;
    CHECK(asked == 1, "the count of lost ranges is off");
    // pages handed to the GPU (vk_mem_zc.c): the watch goes on over them
    PlatShared s;
    const char *why = "";
    if (!plat_shared_open(8 * PG, &s, &why)) return puts(why), 1;
    b[41 * PG] = 5, memcpy(s.map, (const void *)(uintptr_t)(BASE + 40 * PG), 8 * PG);
    plat_mem_protect(BASE + 40 * PG, 8 * PG, PLAT_PROT_READ);
    CHECK(plat_mem_share(BASE + 40 * PG, 8 * PG, &s, 0) == 1 && b[41 * PG] == 5, "the pages were not shared");
    scan(), asked = 0, b[41 * PG] = 6;
    CHECK(s.map[PG] == 6, "a write does not reach the shared memory");
    CHECK(asked == 1, "nobody is asked before a write to a shared page");
    CHECK(scan() == 1 && pages[0] == BASE + 41 * PG, "a write to a shared page is not reported");
    random_run();
    puts(failures ? "failed" : "ok");
    return failures != 0;
}
