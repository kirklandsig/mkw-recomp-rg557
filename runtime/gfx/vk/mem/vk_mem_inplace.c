// Buffers the GPU reads in the game's own pages: with zero-copy pools (vk_mem_zc.c) every storage, vertex and index buffer the
// submit's copy (vk_usnap.c) does not hold, because it is too large or the game has not written it for a while.
// - What the game rewrote of a large one goes out of the CPU's caches (the copy does that for the others as it reads them).
// - MKW_FENCE_EARLY tells the game a submission is done once it is recorded. The game then rewrites such a buffer in
//   place while the GPU still reads it: on a console that wait is for the GPU. The first write to a page of it faults
//   (the write watch of linux_mem.c) and waits there for the GPU, once: the other pages of the same piece find it done.
// The case: a 16 MiB buffer of the scenery's instances on the road to Crown City (RG557, 29/12/2026), ~1 MiB of it
// rewritten in 2 to 9 of 300 frames as the course streams in, every time under the frame that read it. A building drawn
// with the row of the one that took its place stood at the camera for one frame: 11 and 15 such frames in two runs of 75 s
// without the wait, none in the runs with it.
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "gfx.h"
#include "host.h"
#include "vk.h"
#include "vk_exec.h"
#include "vk_mem_internal.h"
#include "vk_usnap_int.h"
#include "platform/platform.h"

#define PG 0x1000ull

static uint64_t *reads;   // per guest page: the submission that read it in place last
// A small buffer the GPU writes itself (the game takes its bytes after a wait of its own, memory_early.c) may share its page
// with what the game writes every frame, and every frame would wait: 512 bytes with the game's next two blocks behind them,
// 28 -> 19 fps (RG557). After IN_A_ROW waits, each at most NEAR submissions after the last, such a buffer no longer holds that
// page. A course streaming in writes a page now and then, 3 times in a row at most: 16 such writes in 30 s of a race went into
// what the GPU still read, two of them into small buffers it writes.
#define IN_A_ROW 16u
#define NEAR 64u
static uint32_t *waited;  // per guest page: the last submission a write to it waited for, 24 bits, and in the low 8 how many in a row
static int let_go(uint64_t page) { return (__atomic_load_n(&waited[page], __ATOMIC_RELAXED) & 255) >= IN_A_ROW; }
static uint64_t guarded;  // the newest submission whose pages are protected: from then on the game may be told it is done
static struct { uint64_t lo, hi; } *list;   // list_lock: what the submission being recorded reads in place
static int nlist, clist;
static PlatMutex list_lock = PLAT_MUTEX_INIT;

static void mark(uint64_t lo, uint64_t hi, uint64_t fence) {
    if (hi > RT_ADDRESS_LIMIT) return;
    for (uint64_t p = lo / PG; p <= (hi - 1) / PG; p++) {
        uint64_t was = __atomic_load_n(&reads[p], __ATOMIC_RELAXED);
        while (was < fence && !__atomic_compare_exchange_n(&reads[p], &was, fence, 1, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {}
    }
    plat_mutex_lock(&list_lock);
    if (nlist == clist && !(list = realloc(list, sizeof *list * (size_t)(clist = clist ? clist * 2 : 1024)))) rt_fatal("vk: out of memory (pages read in place)");
    list[nlist].lo = lo, list[nlist++].hi = hi;
    plat_mutex_unlock(&list_lock);
}

// The write watch's fault, before the page opens: a byte of it is about to be written, and then any of it may be, unseen.
// So the whole page counts. The game may know of the submission's end by an event or a counter too, which come early like
// its fence: from the hand-over on every write waits.
static void before_write(uint64_t addr) {
    const uint64_t fence = __atomic_load_n(&reads[addr / PG], __ATOMIC_ACQUIRE);
    if (!fence || fence > __atomic_load_n(&guarded, __ATOMIC_ACQUIRE) || fence <= vk_sync_fence_done()) return;
    const uint32_t w = __atomic_load_n(&waited[addr / PG], __ATOMIC_RELAXED), apart = ((uint32_t)fence - (w >> 8)) & 0xffffff;
    if ((w & 255) < IN_A_ROW) __atomic_store_n(&waited[addr / PG], (uint32_t)fence << 8 | (apart <= NEAR ? (w & 255) + 1 : 1), __ATOMIC_RELAXED);
    mem_early_write_wait(fence);
}

// Recorded, and about to be handed over: every page it reads in place is protected, whoever opened it since the last query
// (a page holds more than one buffer, and a course streams in at any time).
void vk_mem_in_place_guard(uint64_t fence) {
    static int mode = -1;   // MKW_INPLACE_WAIT (default 1; "ab" to measure)
    if (mode < 0) mode = rt_knob("INPLACE_WAIT", "1");
    __atomic_store_n(&guarded, fence, __ATOMIC_RELEASE);
    if (mem_fence_early && RT_KNOB_ON(mode))   // else the game waits for the GPU itself
        for (int i = 0; i < nlist; i++) plat_ww_guard(list[i].lo, list[i].hi - list[i].lo);
    nlist = 0;
}

// ---- those larger than the copy takes: a few, each bound by many draws

typedef struct { uint64_t addr, size, fence; uint32_t gen; } Large;
#define LARGE 1024
static Large large[LARGE];
static PlatMutex large_lock = PLAT_MUTEX_INIT;   // before gen_lock

static void clean_written(uint64_t lo, uint64_t hi, uint32_t since, uint64_t fence) {   // since: 0 all
    enum { N = 256 };
    for (uint64_t p = lo & ~(PG - 1); p < hi; p += N * PG) {
        uint8_t wrote[N + 1] = {0};
        gen_lock_s();
        for (int i = 0; i < N && p + (uint64_t)i * PG < hi; i++) {
            const uint32_t *g = gen_slot(p + (uint64_t)i * PG, 0);
            wrote[i] = !since || (g && *g > since);
        }
        plat_mutex_unlock_shared(&gen_lock);
        for (int i = 0, k; i < N; i = k + 1) {
            for (k = i; wrote[k];) k++;
            if (k > i) zc_clean(p + (uint64_t)i * PG, p + (uint64_t)k * PG, fence);
        }
    }
}

static int large_use(uint64_t addr, uint64_t n, uint64_t fence) {   // 0: this submission used it before
    plat_mutex_lock(&large_lock);
    const uint32_t h = (uint32_t)((addr >> 4 ^ n) * 0x9E3779B97F4A7C15ull >> 54);
    Large *e = &large[h];
    for (uint32_t k = 1; k < 8 && e->addr && (e->addr != addr || e->size != n); k++) e = &large[(h + k) % LARGE];
    if (e->addr != addr || e->size != n) {
        if (e->addr) e = &large[h];   // no slot near: the first one's buffer starts anew when it comes again
        *e = (Large){.addr = addr, .size = n};
    }
    const int first = e->fence != fence;
    if (first) {
        const uint32_t since = e->gen;
        const int wrote = vk_mem_changed_snap(addr, n, since, vk_texture_epoch(), &e->gen);   // protects its pages again
        if (zc_nc && (wrote || !since)) clean_written(addr, addr + n, wrote < 0 ? 0 : since, fence);
        e->fence = fence;
    }
    plat_mutex_unlock(&large_lock);
    return first;
}

void vk_mem_in_place(uint64_t addr, uint64_t n) {
    static _Thread_local struct { uint64_t addr, n, fence; } seen[256];
    const uint64_t fence = vk_exec_recording_fence();
    if (!fence || !n || !vk_mem_zero_copy()) return;
    if (n > 64ull << 20) n = 64ull << 20;
    typeof(&seen[0]) s = &seen[(addr >> 4 ^ n) * 0x9E3779B97F4A7C15ull >> 56];
    if (s->addr == addr && s->n == n && s->fence == fence) return;
    s->addr = addr, s->n = n, s->fence = fence;
    if (!__atomic_load_n(&reads, __ATOMIC_ACQUIRE)) {
        plat_mutex_lock(&large_lock);
        if (!reads) {
            uint64_t *t = plat_mem_alloc_lazy(RT_ADDRESS_LIMIT / PG * sizeof *t);
            waited = plat_mem_alloc_lazy(RT_ADDRESS_LIMIT / PG * sizeof *waited);
            if (!t || !waited) rt_fatal("vk: no table for the pages read in place");
            __atomic_store_n(&reads, t, __ATOMIC_RELEASE);
            plat_ww_before(before_write);
        }
        plat_mutex_unlock(&large_lock);
    }
    if (n > MAX_RANGE) {
        if (large_use(addr, n, fence)) mark(addr, addr + n, fence);
        return;
    }
    if (usnap_uncached(addr, n)) return;   // the ring's: the copy lacks it for a GPU write only, and the game rewrites it every frame
    const uint64_t first = addr / PG, end = (addr + n - 1) / PG + 1;
    uint64_t p = first;
    while (p < end && !let_go(p)) p++;
    if (p == end || !usnap_gpu_wrote(addr, n)) return mark(addr, addr + n, fence);   // asked last: it walks a list
    for (p = first; p < end; p++)
        if (!let_go(p)) mark(p * PG, (p + 1) * PG, fence);
}
