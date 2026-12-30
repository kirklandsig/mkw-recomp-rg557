// CPU reads of GPU-written storage: mirrored textures the GPU rendered into, written back to their storage when the
// CPU reads it (an invalidate, a memcpy, ReadTexels) or waits for their fence (the small ones). From vk_tex_texel.c.
#include <stdlib.h>
#include <string.h>

#include "gfx.h"
#include "host.h"
#include "nvn_api.h"
#include "nvn_tex.h"
#include "tex.h"
#include "vk.h"
#include "vk_tex_internal.h"
#include "platform/platform.h"

// ---------------------------------------------------------------- CPU reads of GPU-written storage
// A mirrored texture the GPU rendered into holds its texels in its image only; its storage keeps what the CPU last put
// there. The game may still read that storage with the CPU: TotK moves its generated grass maps between pools with
// memcpy once the GPU is done, and the copy then carried zeros. Such a read writes the image back first.
//
// The images are read without the texture lock: every region's copy goes into the upload batch under it, the GPU is
// waited for once without it, and the rows go to storage under it again. Holding it through the wait (one per level
// and layer) stopped the replay's chunk threads, which look textures up under it: with the game a frame ahead
// (MKW_FENCE_AHEAD), the write-back of the small targets at each fence wait (44 a second, 2-player race) held it while
// they slept 228 ms a second on it, and they spent 24 ms a frame off the CPU in their recording (sim2-lock-ahead,
// sim2-ctr2). A hit destroyed meanwhile (no longer listed) or rewritten by the CPU is left alone. One the replay
// recorded a render into meanwhile (its gpu_seq moved) still gets the bytes read, which the CPU waited for, and stays
// dirty for that newer render, as when it was recorded after the write-back. All are checked before any is written, as each write
// is itself a CPU write to storage another hit may share. A hit stays GPU-dirty until its rows are in storage, so a
// CPU read meanwhile (vk_texture_cpu_stale, vk_texture_write_back) still sees it; wb_lock (before the texture lock)
// keeps write-backs one at a time, as the texture lock did, and the recording never takes it.
static PlatMutex wb_lock = PLAT_MUTEX_INIT;
typedef struct {
    Tex *e;
    uint64_t addr, seq;   // to know e is still listed, and whether a render was recorded into it since
    Region g;
    NVNcopyRegion r;
    TexRead rd;
    int ok;
} WbRead;

static int still_listed(const Tex *e, uint64_t addr) {
    for (int i = owned_lower(addr); i < nowned && owned[i]->pub.addr == addr; i++)
        if (owned[i] == e) return 1;
    return 0;
}

// The copies of the images hit[] into the open upload batch (texture lock held); their number, the list in *out.
static int record_reads(Tex **hit, int k, WbRead **out) {
    WbRead *rs = NULL;
    int n = 0, cap = 0;
    for (int i = 0; i < k; i++) {
        Tex *e = hit[i];
        int n0 = n;
        const nvn_texdesc *d = &e->t.d;
        int linear = nvn_tex_is_linear(d), is3d = d->target == NVN_TEXTURE_TARGET_3D;
        uint32_t levels = linear ? 1 : e->pub.levels, layers = linear || is3d ? 1 : e->pub.layers;
        for (uint32_t lv = 0; lv < levels; lv++)
            for (uint32_t ly = 0; ly < layers; ly++) {
                uint32_t nl = lv + e->pub.drop;   // the NVN level of image level lv
                view_t v = {.set_levels = 1, .set_layers = 1, .base_level = (uint8_t)nl, .min_layer = (uint16_t)ly};
                if (n == cap && !(rs = realloc(rs, sizeof *rs * (size_t)(cap = cap ? 2 * cap : 16))))
                    rt_fatal("vk: out of memory for a texture write-back");
                WbRead *w = &rs[n];
                *w = (WbRead){.e = e, .addr = e->pub.addr, .seq = e->gpu_seq};
                w->r = (NVNcopyRegion){.width = (int)mip(d->width, nl),
                                       .height = d->target == 0 || d->target == 3 ? 1 : (int)mip(d->height, nl),
                                       .depth = is3d ? (int)mip(d->depth, nl) : 1};
                if (region_of(&e->t, &v, &w->r, 0, 0, &w->g) && image_read_record(e, &w->g, &w->r, &w->rd)) n++;
            }
        if (n == n0) e->gpu_dirty = 0;   // nothing of it can be read back (ASTC, packed depth-stencil)
    }
    if (!n) free(rs), rs = NULL;
    *out = rs;
    return n;
}

// The rows of reads whose copies are done, into storage (texture lock held); frees rs. ahead: read_ahead's, which a
// full write-back may have overtaken since.
static void finish_reads(WbRead *rs, int n, int ahead) {
    for (int i = 0; i < n; i++) {   // all checked first: the writes below are CPU writes to the storage
        WbRead *w = &rs[i];
        if (!still_listed(w->e, w->addr) || (ahead && !w->e->gpu_dirty)) continue;   // destroyed or written back meanwhile
        w->ok = !rewritten_since_gpu(w->e);
        if (w->e->gpu_seq == w->seq) w->e->gpu_dirty = 0;   // else a newer render, recorded meanwhile, goes back later
    }
    for (int i = 0; i < n; i++) {
        WbRead *w = &rs[i];
        uint8_t *buf = w->ok ? malloc(w->g.img * (size_t)w->g.nz) : NULL;
        if (w->ok && !buf) rt_fatal("vk: out of memory for a texture write-back");
        image_read_rows(&w->g, &w->rd, buf);
        if (buf) storage_texels(&w->e->t, &w->g, &w->r, buf, 1), free(buf);
    }
    // A newer render recorded meanwhile: the rows just written are no CPU write after it (none was, w->ok), or it would be
    // dropped for them.
    for (int i = 0; i < n; i++)
        if (rs[i].ok && rs[i].e->gpu_dirty) storage_rewritten(rs[i].e, 0, &rs[i].e->gpu_gen), gpu_base_note(rs[i].e);
    free(rs);
}

// hit: oldest render first. Called holding the texture lock once (lock()), which it leaves and takes again.
static void write_back_hits(Tex **hit, int k) {
    WbRead *rs;
    const int n = record_reads(hit, k, &rs);
    if (!n) return;
    unlock();
    vk_upload_flush(1);
    lock();
    finish_reads(rs, n, 0);
}

// Mirrored textures overlapping [addr, addr+size) that the GPU wrote since their last write-back.
static int owned_dirty(uint64_t addr, uint64_t size, Tex **hit) {
    int n = 0;
    for (int i = owned_lower(addr > max_owned ? addr - max_owned : 0); i < nowned && owned[i]->pub.addr < addr + size; i++) {
        Tex *e = owned[i];
        if (__atomic_load_n(&e->gpu_dirty, __ATOMIC_RELAXED) && e->pub.addr + e->t.L.size > addr) {
            if (!hit) return 1;
            hit[n++] = e;
        }
    }
    return n;
}

size_t vk_texture_texel_span(const tex_t *t, const view_t *v, const NVNcopyRegion *r, uint64_t row, uint64_t img) {
    Region g;
    if (!region_of(t, v, r, row, img, &g)) return 0;
    return (size_t)(g.nz - 1) * g.img + (g.hb - 1) * g.row + g.wb;
}

int vk_texture_cpu_stale(uint64_t addr, uint64_t size) {
    if (!size || !__atomic_load_n(&nowned, __ATOMIC_ACQUIRE)) return 0;
    plat_mutex_lock_shared(&owned_lock);
    int dirty = owned_dirty(addr, size, NULL);
    plat_mutex_unlock_shared(&owned_lock);
    return dirty;
}

// The newest submission recorded to write a GPU-written mirrored texture overlapping [addr, addr+size); 0: none.
uint64_t vk_texture_dirty_fence(uint64_t addr, uint64_t size) {
    if (!size || !__atomic_load_n(&nowned, __ATOMIC_ACQUIRE)) return 0;
    lock();
    uint64_t f = 0;
    for (int i = owned_lower(addr > max_owned ? addr - max_owned : 0); i < nowned && owned[i]->pub.addr < addr + size; i++) {
        const Tex *e = owned[i];
        if (!e->gpu_dirty || e->pub.addr + e->t.L.size <= addr) continue;
        if (e->gpu_fence > f) f = e->gpu_fence;
        if (e->wr_fence > f) f = e->wr_fence;
    }
    unlock();
    return f;
}

// The image is the newest content only while nothing wrote the storage since the GPU render: TotK finalizes grass maps,
// reuses their storage for new data and memcpys that data on, and writing the old image back first handed the copy
// a stale map or stale resource bytes (wrong textures in the distance). Every hit is checked before any is written
// back, since a write-back is itself a CPU write to storage another hit may share; the hits then go back oldest render
// first, so where two descriptors share storage the newer render wins.
void vk_texture_write_back(uint64_t addr, uint64_t size) {
    plat_mutex_lock(&wb_lock);
    lock();
    Tex **hit = malloc(sizeof *hit * (size_t)(nowned + 1));
    if (!hit) rt_fatal("vk: out of memory for a texture write-back");
    int n = owned_dirty(addr, size, hit), k = 0;   // owned[] cannot change while tex_lock is held
    for (int i = 0; i < n; i++) {
        if (rewritten_since_gpu(hit[i])) hit[i]->gpu_dirty = 0;
        else hit[k++] = hit[i];
    }
    for (int i = 1; i < k; i++)
        for (int j = i; j > 0 && hit[j - 1]->gpu_seq > hit[j]->gpu_seq; j--) {
            Tex *x = hit[j];
            hit[j] = hit[j - 1], hit[j - 1] = x;
        }
    write_back_hits(hit, k);
    for (int i = 0; i < k; i++) perf_count(PERF_CNT_WB);
    for (int i = k; i < n; i++) perf_count(PERF_CNT_WB_SKIP);
    free(hit);
    unlock();
    plat_mutex_unlock(&wb_lock);
}

// TotK's grass system renders a 128x128 RGBA8 map of cut and trampled grass into a CPU-cached pool every frame and its
// CPU code reads the pool bytes without nvnMemoryPoolInvalidateMappedRange (cut reactions: blades, insects, the cut
// itself). On the Switch the bytes are there once the frame's fence has passed. So when the
// CPU waits for a fence, mirrored targets up to WB_SMALL bytes rendered by work up to that fence go back to their
// storage, unless the CPU rewrote it since. Larger targets still go back on an invalidate, memcpy or ReadTexels.
// Pitch textures go back at the fence whatever their size (wb_at_fence). MKW fills, on the GPU, three pitch RGBA16F
// textures for each animation of its instanced characters (scale, rotation, translation: 8x1218 texels, 0x80 bytes a
// row, 152 KiB each) and its CPU code reads the pool bytes with plain loads, every frame, for each bone (1.8.0:
// main+0x42bea0). Left on the GPU, the storage stayed as the heap had it: zeros gave the bones scale 0 and stale bytes
// gave huge matrices, the giant triangles over Shy Guy Bazaar (#72; free roam there, the same drive: 17 of 600 frames
// wrong, then 0).
int vk_texture_small_dirty(void) { return __atomic_load_n(&small_pending, __ATOMIC_ACQUIRE); }


// MKW_TEX_READ_AHEAD (default 1; 0; "ab"): the copies those write-backs need are queued by the replay right behind the
// submission that rendered the textures, instead of at the game's fence wait. There the copy goes to the end of the one
// queue: with the next frame already sent (MKW_FENCE_EARLY, MKW_FENCE_AHEAD, a GPU that is behind) the game's main
// thread waited for that whole frame's work, 29 of 54 ms on a Mali-G615 (26/12/2026); at best for one more round trip.
typedef struct { WbRead *rs; int n; uint64_t fence, batch; } ReadAhead;
#define RA_MAX 64
static ReadAhead ra[RA_MAX];   // ra_lock: oldest first
static int nra;
static PlatMutex ra_lock = PLAT_MUTEX_INIT;

void vk_texture_read_ahead_small(uint64_t fence) {   // the replay thread
    static int mode = -1;
    if (mode < 0) mode = rt_knob("TEX_READ_AHEAD", "1");
    if (!RT_KNOB_ON(mode) || !vk_texture_small_dirty()) return;
    plat_mutex_lock(&ra_lock);
    const int full = nra == RA_MAX;
    plat_mutex_unlock(&ra_lock);
    if (full) return;   // nobody waits for fences: they go back when somebody does
    Tex *hit[64];
    int n = 0;
    WbRead *rs;
    lock();
    plat_mutex_lock_shared(&owned_lock);
    for (int i = 0; i < nowned && n < 64; i++) {
        Tex *e = owned[i];
        if (e->gpu_dirty && e->gpu_fence == fence && wb_at_fence(&e->t.d, e->t.L.size)) hit[n++] = e;
    }
    plat_mutex_unlock_shared(&owned_lock);
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && hit[j - 1]->gpu_seq > hit[j]->gpu_seq; j--) {
            Tex *x = hit[j];
            hit[j] = hit[j - 1], hit[j - 1] = x;
        }
    n = n ? record_reads(hit, n, &rs) : 0;
    unlock();
    if (!n) return;
    const uint64_t batch = vk_upload_flush(0);
    plat_mutex_lock(&ra_lock);
    ra[nra++] = (ReadAhead){rs, n, fence, batch};   // the replay alone adds
    plat_mutex_unlock(&ra_lock);
}

// Those of submissions up to fence, into storage. wb_lock held.
static void take_read_ahead(uint64_t fence) {
    for (;;) {
        ReadAhead r = {0};
        plat_mutex_lock(&ra_lock);
        if (nra && ra[0].fence <= fence) r = ra[0], memmove(ra, ra + 1, sizeof *ra * (size_t)--nra);
        plat_mutex_unlock(&ra_lock);
        if (!r.n) return;
        vk_upload_wait(r.batch);
        lock();
        finish_reads(r.rs, r.n, 1);
        unlock();
    }
}

void vk_texture_write_back_small(uint64_t fence) {
    plat_mutex_lock(&wb_lock);
    take_read_ahead(fence);
    lock();
    __atomic_store_n(&small_pending, 0, __ATOMIC_RELAXED);
    plat_mutex_lock_shared(&owned_lock);
    int n = 0, later = 0;
    for (int i = 0; i < nowned; i++) n += owned[i]->gpu_dirty && wb_at_fence(&owned[i]->t.d, owned[i]->t.L.size);
    Tex **hit = n ? malloc(sizeof *hit * (size_t)n) : NULL;
    if (n && !hit) rt_fatal("vk: out of memory for a texture write-back");
    n = 0;
    for (int i = 0; i < nowned; i++) {
        Tex *e = owned[i];
        if (!e->gpu_dirty || !wb_at_fence(&e->t.d, e->t.L.size)) continue;
        if (e->gpu_fence > fence) later = 1;
        else hit[n++] = e;
    }
    plat_mutex_unlock_shared(&owned_lock);
    if (later) __atomic_store_n(&small_pending, 1, __ATOMIC_RELEASE);
    int k = 0;
    for (int i = 0; i < n; i++) {
        if (rewritten_since_gpu(hit[i])) hit[i]->gpu_dirty = 0;
        else hit[k++] = hit[i];
    }
    for (int i = 1; i < k; i++)
        for (int j = i; j > 0 && hit[j - 1]->gpu_seq > hit[j]->gpu_seq; j--) {
            Tex *x = hit[j];
            hit[j] = hit[j - 1], hit[j - 1] = x;
        }
    static volatile int32_t n_pitch;   // (before the write-back, which leaves the lock: a hit may be gone after it)
    for (int i = 0; i < k; i++)
        if (hit[i]->t.L.size > WB_SMALL)
            log_limited(&n_pitch, "pitch texture %#llx %ux%u format %#x (%llu bytes) written back to its storage at fence %llu",
                        (unsigned long long)hit[i]->pub.addr, hit[i]->t.d.width, hit[i]->t.d.height, hit[i]->t.d.format,
                        (unsigned long long)hit[i]->t.L.size, (unsigned long long)fence);
    write_back_hits(hit, k);
    for (int i = 0; i < k; i++) perf_count(PERF_CNT_WB);
    for (int i = k; i < n; i++) perf_count(PERF_CNT_WB_SKIP);
    free(hit);
    unlock();
    plat_mutex_unlock(&wb_lock);
}

