// BC textures on a GPU without textureCompressionBC (Mali): decoded on the CPU at upload into the plain format
// tex_vk_format gives them, or written as ASTC 4x4: BC1 (vk_astc_bc1.c) and BC6H (HDR, vk_astc_hdr.c), over the texture
// workers. Block decoder: bcdec (MIT, iOrange).
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "vk.h"
#include "vk_astc_bc1.h"
#include "vk_astc_hdr.h"
#include "vk_tex_internal.h"
#include "cfg.h"
#include "host.h"
#include "nvn_hmap.h"
#include "platform/platform.h"
#ifdef __ANDROID__
#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
#define BCDEC_BC4BC5_PRECISE
#define BCDEC_IMPLEMENTATION
#define BCDEC_STATIC
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-function"
#include <bcdec.h>
#pragma clang diagnostic pop

typedef struct { const uint8_t *src; uint8_t *dst; uint32_t w, h, rb, bytes; int kind, sgn, astc; } BcJob;
#define ROWS_PER_ITEM 8u

static void bc_rows(void *ctx, uint32_t item) {
    const BcJob *J = ctx;
    const uint32_t rows = (J->h + 3) / 4, last = (item + 1) * ROWS_PER_ITEM < rows ? (item + 1) * ROWS_PER_ITEM : rows;
    const uint32_t blk = J->kind == 1 || J->kind == 4 ? 8 : 16;
    for (uint32_t by = item * ROWS_PER_ITEM; by < last; by++)
        for (uint32_t bx = 0; bx < (J->w + 3) / 4; bx++) {
            const uint8_t *s = J->src + (size_t)by * J->rb + (size_t)bx * blk;
            uint8_t px[4 * 4 * 8];
            if (J->astc) {
                uint8_t *d = J->dst + ((size_t)by * ((J->w + 3) / 4) + bx) * 16;
                if (J->kind == 1) {
                    vk_astc_bc1_block(s, d);
                    continue;
                }
                uint16_t rgb[48];
                bcdec_bc6h_half(s, rgb, 12, 0);
                vk_astc_hdr_block(rgb, d);
                continue;
            }
            const int pitch = (int)(4 * J->bytes);
            switch (J->kind) {
            case 1: bcdec_bc1(s, px, pitch); break;
            case 2: bcdec_bc2(s, px, pitch); break;
            case 3: bcdec_bc3(s, px, pitch); break;
            case 4: bcdec_bc4(s, px, pitch, J->sgn); break;
            case 5: bcdec_bc5(s, px, pitch, J->sgn); break;
            case 6: {   // RGB half floats: alpha 1 added
                uint16_t rgb[48], *o = (uint16_t *)(void *)px;
                bcdec_bc6h_half(s, rgb, 12, J->sgn);
                for (int i = 0; i < 16; i++) o[4 * i] = rgb[3 * i], o[4 * i + 1] = rgb[3 * i + 1], o[4 * i + 2] = rgb[3 * i + 2], o[4 * i + 3] = 0x3c00;
                break;
            }
            default: bcdec_bc7(s, px, pitch); break;
            }
            const uint32_t cw = J->w - bx * 4 < 4 ? J->w - bx * 4 : 4, ch = J->h - by * 4 < 4 ? J->h - by * 4 : 4;
            for (uint32_t y = 0; y < ch; y++)
                memcpy(J->dst + ((size_t)(by * 4 + y) * J->w + bx * 4) * J->bytes, px + y * (size_t)pitch, (size_t)cw * J->bytes);
        }
}

void vk_bc_decode(const TexVkFormat *f, const uint8_t *src, uint32_t rb, uint32_t w, uint32_t h, uint8_t *dst) {
    BcJob j = {src, dst, w, h, rb, f->bc_bytes, f->bc, f->bc_signed, f->bc_astc};
    const uint32_t items = ((h + 3) / 4 + ROWS_PER_ITEM - 1) / ROWS_PER_ITEM;
    if ((uint64_t)w * h >= 256u * 256u) tex_par_for(items, bc_rows, &j);
    else for (uint32_t i = 0; i < items; i++) bc_rows(&j, i);
}

// The BC6H textures encoded as ASTC HDR, kept between runs (MKW_HDR_CACHE: MiB of <game dir>/hdr-cache.bin, default 4096, 0 none).
// They are the game's lightmaps, streamed in during a race: 99 of them took 615 ms of 40 s of a Grand Prix and three
// quarters of the texture time in its late frames (Dimensity 8300, 27/12/2026), and the blocks are the same each time.
// The file is a magic number and records, each a head and its blocks, only ever added to. A record is found by the hash of
// the texture's storage and its shape, and its blocks are checked against their own hash; a record cut short ends the file.
#define HC_MAGIC 0x3130434448574b4dull   // "MKWHDC01": the last two digits change with vk_astc_hdr_block's output
typedef struct { uint64_t key, size, sum; } HcHead;
typedef struct HcJob { struct HcJob *next; HcHead h; uint8_t *data; } HcJob;
static struct {
    PlatMutex lock;
    PlatCond work;
    nvn_hmap at;             // key -> offset of its head
    int fd, writer;
    uint64_t end, cap, queued;
    HcJob *first, *last;
    int64_t hits, misses;
} HC = {.lock = PLAT_MUTEX_INIT, .work = PLAT_COND_INIT, .at = {.klen = 8}, .fd = -1};
static PlatOnce hc_once = PLAT_ONCE_INIT;

static void hc_open(void *arg) {
    (void)arg;
    const char *e = cfg_get("MKW_HDR_CACHE");
    HC.cap = (e && *e ? strtoull(e, NULL, 10) : 4096) << 20;
    if (!HC.cap) return;
    char path[PLAT_PATH_MAX];
    snprintf(path, sizeof path, "%s/hdr-cache.bin", cfg_game_dir());
    const int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) {
        rt_log("vk: %s cannot be opened: the lightmaps are encoded anew each run (MKW_HDR_CACHE)", path);
        return;
    }
    uint64_t magic = 0;
    struct stat st;
    if (fstat(fd, &st) || pread(fd, &magic, 8, 0) != 8 || magic != HC_MAGIC) {
        magic = HC_MAGIC;
        if (ftruncate(fd, 0) || pwrite(fd, &magic, 8, 0) != 8) {
            close(fd);
            return;
        }
        st.st_size = 8;
    }
    uint64_t at = 8;
    HcHead h;
    int n = 0;
    while (pread(fd, &h, sizeof h, (off_t)at) == sizeof h && h.size && h.size <= (uint64_t)st.st_size - at - sizeof h) {
        nvn_hm_put(&HC.at, &h.key, (void *)(uintptr_t)at);
        at += sizeof h + h.size, n++;
    }
    HC.end = at, HC.fd = fd;
    rt_log("vk: %d lightmaps ready as ASTC HDR, %.1f MiB (MKW_HDR_CACHE)", n, (double)at / 1048576);
}

int vk_hdr_cache_get(uint64_t key, uint8_t *dst, uint64_t size) {
    plat_once(&hc_once, hc_open, NULL);
    if (HC.fd < 0) return 0;
    plat_mutex_lock(&HC.lock);
    const uint64_t at = (uint64_t)(uintptr_t)nvn_hm_get(&HC.at, &key);
    if (at) HC.hits++;
    else HC.misses++;
    if ((HC.hits + HC.misses) % 256 == 0)
        rt_log("vk: lightmaps: %lld read back, %lld encoded (MKW_HDR_CACHE)", (long long)HC.hits, (long long)HC.misses);
    plat_mutex_unlock(&HC.lock);
    if (!at) return 0;
    HcHead h;
    uint8_t *b = malloc(size);   // staging may be uncached: the sum is taken here
    const int ok = b && pread(HC.fd, &h, sizeof h, (off_t)at) == sizeof h && h.key == key && h.size == size &&
                   pread(HC.fd, b, size, (off_t)(at + sizeof h)) == (ssize_t)size && vk_texpre_hash(b, size) == h.sum;
    if (ok) memcpy(dst, b, size);
    free(b);
    return ok;
}

static void hc_writer(void *arg) {
    (void)arg;
    plat_thread_background();
    plat_mutex_lock(&HC.lock);
    for (;;) {
        while (!HC.first) plat_cond_wait(&HC.work, &HC.lock);
        HcJob *j = HC.first;
        if (!(HC.first = j->next)) HC.last = NULL;
        const uint64_t at = HC.end;
        const int room = at + sizeof j->h + j->h.size <= HC.cap && !nvn_hm_get(&HC.at, &j->h.key);
        plat_mutex_unlock(&HC.lock);
        int ok = 0;
        if (room) {
            j->h.sum = vk_texpre_hash(j->data, j->h.size);
            ok = pwrite(HC.fd, j->data, j->h.size, (off_t)(at + sizeof j->h)) == (ssize_t)j->h.size &&
                 pwrite(HC.fd, &j->h, sizeof j->h, (off_t)at) == sizeof j->h;   // the head last: a record without it ends the file
        }
        plat_mutex_lock(&HC.lock);
        if (ok) nvn_hm_put(&HC.at, &j->h.key, (void *)(uintptr_t)at), HC.end = at + sizeof j->h + j->h.size;
        HC.queued -= j->h.size;
        free(j->data), free(j);
    }
}

void vk_hdr_cache_put(uint64_t key, uint8_t *data, uint64_t size) {   // data is the cache's from here on
    HcJob *j = HC.fd >= 0 ? calloc(1, sizeof *j) : NULL;
    plat_mutex_lock(&HC.lock);
    if (j && !HC.writer) HC.writer = plat_thread_spawn(hc_writer, NULL, "hdr cache", 0) ? 1 : -1;
    if (!j || HC.writer < 0 || HC.queued + size > 64ull << 20) {
        plat_mutex_unlock(&HC.lock);
        free(j), free(data);
        return;
    }
    *j = (HcJob){.h = {.key = key, .size = size}, .data = data};
    if (HC.last) HC.last->next = j;
    else HC.first = j;
    HC.last = j, HC.queued += size;
    plat_cond_broadcast(&HC.work);
    plat_mutex_unlock(&HC.lock);
}
#else
int vk_hdr_cache_get(uint64_t key, uint8_t *dst, uint64_t size) { return (void)key, (void)dst, (void)size, 0; }
void vk_hdr_cache_put(uint64_t key, uint8_t *data, uint64_t size) { (void)key, (void)size, free(data); }
void vk_bc_decode(const TexVkFormat *f, const uint8_t *src, uint32_t rb, uint32_t w, uint32_t h, uint8_t *dst) {
    (void)f, (void)src, (void)rb, (void)w, (void)h, (void)dst;
}
#endif
