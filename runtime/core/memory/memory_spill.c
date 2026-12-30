// Spilled pages (MKW_MEM_SPILL): game memory that only the runtime reads, and seldom, leaves RAM for a file of our
// own and comes back when something touches it. The case is the NVN pools without CPU access the GPU never uses
// directly (vk_mem_spill.c picks them): their bytes are the game's textures, which the runtime reads only to upload a
// texture cut from them, and they held ~0.8 GB of a race's peak (ram4b). The GPU cannot hand those bytes back (an
// ASTC texture is a decode of them, an evicted one is gone), so they go to the file.
// A spilled page is inaccessible (trapped == 4) and its bytes are in its slot of the file (slot 0: the page was all
// zero, nothing written); the first access to one, a read or a write, by the game or a runtime thread, fills it
// (plat_mem_poke writes through the protection, so no other thread sees it before it holds them) and the spilled pages
// right after it, then they are read-write again. Every path that thaws fills the pages it covers first, as with the
// read traps (memory.c). Under frz_lock. Linux only: it needs the trap map (mem_trap_init) and a scratch file. Off while
// capturing (MKW_CAPTURE): the capture reads guest pages holding frz_lock (cap_mem.c mem_hold_layout), and a spilled
// page's fault would wait on that same lock.
// The write watch (plat_mem_written) must not see a spill or a fill: dropping a written page loses its written mark,
// so a run with a write not yet collected (mem_marks_pending) is not spilled (vk_mem_spill.c collects them just before);
// the fill's own write through the protection marks the pages, so it clears those marks (nothing else could write them
// meanwhile). A dropped page has lost its write protection too, which a resetting scan reports as a write
// (linux_mem.c MKW_WW_FAST): the texture checks then read every spilled page of a texture in use, which filled it
// back, and the next sweep spilled it again (~50 MiB every 5 s in 0.1.26 and 0.1.27), so the spill takes that mark too.
// A page spilled again whose bytes are those its slot holds is not written again (the slot's hash), and a block the game
// wrote into since stays, longer each time (mem_spill_cooling, set by the sweep; the first minute by default): with every
// such pool of the game spilled (MKW_MEM_SPILL_ANY) a race on an RG557 read back 100-200 MiB every 5 s, most of it only
// read, and wrote the rest again: ~20 GB an hour on a phone's flash (29/12/2026).
// Without a write watch the texture checks hash the storage at every submission, which would fill it back each time:
// off there.
#include <string.h>

#define XXH_INLINE_ALL   // header-only, as the other runtime users: the build links no xxhash library
#include <xxhash.h>

#include "cfg.h"
#include "host.h"
#include "memory_int.h"

#define PAGE 0x1000ull
#define FILL_PAGES 64     // a fault fills up to this many spilled pages from it on: readers go through a texture in order
#define CHUNK_PAGES 64    // pages spilled per frz_lock hold: the game's faults wait no longer than that (512: up to 15 ms on a Mali-G615 phone)

static int on = -1;
static PlatFile *file;
static uint32_t *slot;      // frz_lock: per guest page, its slot in the file (0 none); kept when the page is filled, so a
                            // page spilled again writes the same place
static uint64_t *slot_sum;   // frz_lock: per guest page, the hash of what its slot holds
#define COOL_SHIFT 16        // blocks of 64 KiB
#define COOL_MAX 4           // cool_ms doubles this often at most
static uint32_t cool_ms;     // 0: a block may be spilled again at once
static struct { uint32_t until; uint8_t times; } *cool;   // frz_lock: per block, not spilled before then (plat_now_ms)
static uint32_t nslots;     // frz_lock: slots handed out (slot k is at (k - 1) * PAGE)
static int64_t nspilled;    // frz_lock: pages spilled now
static volatile int64_t counts[5];   // pages spilled, of them all zero, filled by an access, by a thaw; written to the file
static uint8_t buf[FILL_PAGES * PAGE];   // frz_lock
static int64_t hold_max_ns;   // the longest frz_lock hold of a spill chunk since mem_spill_hold_max took it

// The file grows on the executable's volume, which can be the system disk with the game on another (#806: 1.8 GB free
// on / with the game on an external drive, the desktop warning of 0 MiB): it stops growing while less than RESERVE
// is free there (2 GiB), and the pages that would need a new slot stay in RAM. Checked once per STEP of growth.
#define STEP (16ull << 20)
static uint64_t reserve = 2048ull << 20;   // frz_lock
static int64_t room;   // frz_lock: bytes the file may grow before the next check
static int full;       // frz_lock: the last check found the volume below the reserve

void mem_spill_reserve(uint64_t bytes) {
    plat_mutex_lock(&frz_lock);
    reserve = bytes, room = 0;
    plat_mutex_unlock(&frz_lock);
}

static int grow_ok_locked(void) {
    if (room > 0) return 1;
    int64_t free = plat_file_fs_free(file);
    int was = full;
    full = free >= 0 && (uint64_t)free < reserve + STEP;
    if (full != was)
        rt_log(full ? "mem: spill file stops growing: %lld MiB free on its volume (keeps %llu MiB free)"
                    : "mem: spill file grows again: %lld MiB free on its volume (keeps %llu MiB free)",
               (long long)(free >> 20), (unsigned long long)(reserve >> 20));
    if (full) return 0;
    room = (int64_t)STEP;
    return 1;
}

int mem_spill_on(void) {
    if (on >= 0) return on;
    on = 0;
    if (!rt_knob("MEM_SPILL", "1")) return 0;
    const char *cap = cfg_get("MKW_CAPTURE");
    if (cap && *cap && strcmp(cap, "0")) {
        rt_log("mem: MKW_MEM_SPILL is off while capturing (MKW_CAPTURE)");
        return 0;
    }
    char dir[4096];
    char *sep = plat_exe_path(dir, sizeof dir) ? plat_last_sep(dir) : NULL;
    if (sep) *sep = 0;
    uint64_t probe;
    if (plat_mem_written(mem_layout()->heap.base, PAGE, &probe, 1, 0) == UINT64_MAX) {
        rt_log("mem: MKW_MEM_SPILL is off without a write watch (texture checks would read it all back)");
        return 0;
    }
    if (!mem_trap_init() || !sep || !(slot = plat_mem_alloc(RT_ADDRESS_LIMIT / PAGE * sizeof *slot)) ||
        !(slot_sum = plat_mem_alloc_lazy(RT_ADDRESS_LIMIT / PAGE * sizeof *slot_sum)) ||
        !(cool = plat_mem_alloc_lazy((RT_ADDRESS_LIMIT >> COOL_SHIFT) * sizeof *cool)) ||
        !(file = plat_file_scratch(dir))) {
        rt_log("mem: MKW_MEM_SPILL unavailable here (needs the trap map and a scratch file beside the executable)");
        return 0;
    }
    rt_log("mem: spilling pools only the runtime reads to a file in %s (MKW_MEM_SPILL)", dir);
    return on = 1;
}

// frz_lock held: the spilled page of p and those right after it, up to FILL_PAGES, back in memory and read-write.
void mem_spill_fill_locked(uint64_t p, int why) {
    p &= ~(PAGE - 1);
    uint64_t n = 1;
    while (n < FILL_PAGES && trapped[p / PAGE + n] == 4) n++;
    for (uint64_t i = 0; i < n;) {   // runs of consecutive slots read at once; zero pages were dropped and read zero
        uint32_t s = slot[p / PAGE + i];
        uint64_t k = 1;
        while (s && i + k < n && slot[p / PAGE + i + k] == s + k) k++;
        if (s && (plat_file_pread(file, buf, (uint32_t)(k * PAGE), (uint64_t)(s - 1) * PAGE) != (int64_t)(k * PAGE) ||
                  !plat_mem_poke(p + i * PAGE, buf, k * PAGE)))
            rt_fatal("memory: filling the spilled page %#llx failed", (unsigned long long)(p + i * PAGE));
        i += k;
    }
    uint64_t marks[FILL_PAGES];
    plat_mem_written(p, n * PAGE, marks, FILL_PAGES, 1);   // the poke's own marks
    if (!plat_mem_protect(p, n * PAGE, PLAT_PROT_RW))
        rt_fatal("memory: giving back the spilled pages %#llx+%#llx failed", (unsigned long long)p,
                 (unsigned long long)(n * PAGE));
    memset(trapped + p / PAGE, 0, n);
    nspilled -= (int64_t)n;
    plat_add64(&counts[why == 1 ? 2 : 3], (int64_t)n);
}

static int zero_page(const uint8_t *q) {
    const uint64_t *w = (const uint64_t *)q;
    for (int i = 0; i < (int)(PAGE / 8); i++)
        if (w[i]) return 0;
    return 1;
}

// frz_lock held: the write watch's marks of [a, b) taken, its pages protected again. Nobody can have written them.
static void unmark_locked(uint64_t a, uint64_t b) {
    uint64_t marks[FILL_PAGES];
    for (; a < b; a += FILL_PAGES * PAGE)
        plat_mem_written(a, b - a < FILL_PAGES * PAGE ? b - a : FILL_PAGES * PAGE, marks, FILL_PAGES, 1);
}

static int cooling(uint64_t p, uint32_t now) {   // frz_lock held
    const uint32_t until = cool[p >> COOL_SHIFT].until;
    return until && (int32_t)(until - now) > 0;
}

// The game rewrote a page of p's block since its last spill: the block stays in RAM for a while once it is back.
static void cool_locked(uint64_t p) {
    const uint32_t ms = __atomic_load_n(&cool_ms, __ATOMIC_RELAXED), now = plat_now_ms();
    const uint64_t b = p >> COOL_SHIFT;
    if (!ms || cooling(p, now)) return;   // once a spill
    cool[b].until = (now + (ms << cool[b].times)) | 1;
    if (cool[b].times < COOL_MAX) cool[b].times++;
}

// frz_lock held: the read-write run [a, b) with no trap spilled; 0 when the file refused it (nothing changed).
static int spill_run_locked(uint64_t a, uint64_t b) {
    memset(trapped + a / PAGE, 4, (b - a) / PAGE);   // before the protection: a write fault in between finds it
    if (!plat_mem_protect(a, b - a, PLAT_PROT_READ) || mem_marks_pending(a, b - a)) {
        if (!plat_mem_protect(a, b - a, PLAT_PROT_RW)) rt_fatal("memory: undoing a spill at %#llx failed",
                                                               (unsigned long long)a);
        memset(trapped + a / PAGE, 0, (b - a) / PAGE);
        return 0;
    }
    int64_t zeros = 0, wrote = 0;
    uint8_t same[CHUNK_PAGES] = {0};   // the slot holds these bytes already
    // Slots first, then one write per run of pages with consecutive slots (a page spilled for the first time takes
    // the next slot, so a fresh run is one write, not one per page: frz_lock is held through it, and the game's
    // faults wait on it).
    for (uint64_t q = a; q < b; q += PAGE) {
        uint32_t *s = &slot[q / PAGE];
        if (zero_page((const uint8_t *)(uintptr_t)q)) {
            *s = 0, zeros++;   // a slot it had stays unused: the file may hold a stale copy there, never read
            continue;
        }
        const int fresh = !*s;
        if (!*s && grow_ok_locked()) *s = ++nslots, room -= (int64_t)PAGE;
        if (!*s) goto undo;
        const uint64_t sum = XXH3_64bits((const void *)(uintptr_t)q, PAGE);
        same[(q - a) / PAGE] = !fresh && slot_sum[q / PAGE] == sum;
        if (!fresh && !same[(q - a) / PAGE]) cool_locked(q);
        slot_sum[q / PAGE] = sum;
    }
    for (uint64_t q = a; q < b;) {
        uint32_t s = slot[q / PAGE];
        if (!s || same[(q - a) / PAGE]) {
            q += PAGE;
            continue;
        }
        uint64_t k = 1;
        while (q + k * PAGE < b && k < 4096 && slot[q / PAGE + k] == s + k && !same[(q - a) / PAGE + k]) k++;
        if (plat_file_pwrite(file, (const void *)(uintptr_t)q, (uint32_t)(k * PAGE), (uint64_t)(s - 1) * PAGE) !=
            (int64_t)(k * PAGE))
            goto undo;
        q += k * PAGE, wrote += (int64_t)k;
    }
    if (!plat_mem_protect(a, b - a, PLAT_PROT_NONE) || !plat_mem_drop(a, b - a))
        rt_fatal("memory: spilling %#llx+%#llx failed", (unsigned long long)a, (unsigned long long)(b - a));
    unmark_locked(a, b);
    nspilled += (int64_t)((b - a) / PAGE);
    plat_add64(&counts[0], (int64_t)((b - a) / PAGE));
    plat_add64(&counts[1], zeros), plat_add64(&counts[4], wrote);
    return 1;
undo:
    memset(slot_sum + a / PAGE, 0, (b - a) / PAGE * sizeof *slot_sum);   // some slots may not have been written
    if (!plat_mem_protect(a, b - a, PLAT_PROT_RW)) rt_fatal("memory: undoing a spill at %#llx failed",
                                                           (unsigned long long)a);
    memset(trapped + a / PAGE, 0, (b - a) / PAGE);
    return 0;
}

void mem_spill_cooling(uint32_t ms) { __atomic_store_n(&cool_ms, ms, __ATOMIC_RELAXED); }

uint64_t mem_spill(uint64_t lo, uint64_t hi) {
    lo = (lo + PAGE - 1) & ~(PAGE - 1), hi &= ~(PAGE - 1);
    if (lo >= hi || !mem_spill_on() || !watched(lo, hi - lo)) return 0;
    uint64_t done = 0;
    const uint32_t now = __atomic_load_n(&cool_ms, __ATOMIC_RELAXED) ? plat_now_ms() : 0;
    for (uint64_t c = lo; c < hi; c += CHUNK_PAGES * PAGE) {
        uint64_t ce = hi - c > CHUNK_PAGES * PAGE ? c + CHUNK_PAGES * PAGE : hi;
        plat_mutex_lock(&frz_lock);
        uint64_t t0 = plat_now_ns();
        mem_thaw_regions_locked(c, ce - c);   // a frozen region is read-only as a whole: its thaw would undo the spill
        for (uint64_t x = c, y; x < ce; x = y) {
            if (plat_mem_state(x, ce, &y) != PLAT_PROT_RW) continue;
            for (uint64_t a = x, b; a < y; a = b) {   // runs of pages with no other trap, in no block that stays
                while (a < y && (trapped[a / PAGE] || cooling(a, now))) a += PAGE;
                b = a;
                while (b < y && !trapped[b / PAGE] && !cooling(b, now)) b += PAGE;
                if (a < b && spill_run_locked(a, b)) done += b - a;
            }
        }
        uint64_t held = plat_now_ns() - t0;
        plat_mutex_unlock(&frz_lock);
        if (held > (uint64_t)__atomic_load_n(&hold_max_ns, __ATOMIC_RELAXED))
            __atomic_store_n(&hold_max_ns, (int64_t)held, __ATOMIC_RELAXED);
    }
    return done;
}

int64_t mem_spill_hold_max_us(void) { return __atomic_exchange_n(&hold_max_ns, 0, __ATOMIC_RELAXED) / 1000; }

int64_t mem_spill_pages(void) { return __atomic_load_n(&nspilled, __ATOMIC_RELAXED); }

void mem_spill_stats(int64_t out[6]) {
    out[0] = mem_spill_pages();
    for (int i = 0; i < 5; i++) out[i + 1] = __atomic_load_n(&counts[i], __ATOMIC_RELAXED);
}
