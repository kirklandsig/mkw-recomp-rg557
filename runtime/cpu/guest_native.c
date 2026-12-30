// The game's code run natively. Switch 2 and an AArch64 host share the instruction set, so on such a host the game's own
// .text can run as it is, at the addresses it was linked for (guest addresses are host addresses already): no lifted C,
// whose registers live in memory and whose stores each mark a page (one hot function: 584 guest instructions, 4 000 lifted
// ones). The idea is that of the "native code execution" of Switch emulators on Arm (Skyline, yuzu); the code is ours.
//
// What the host must do itself is patched in .text before it is made executable: each such instruction becomes a branch to
// a stub in a pool within reach of B (+-128 MiB):
//   SVC, BRK, UDF           rt_svc / rt_brk / rt_udf
//   MRS TPIDRRO_EL0 / TPIDR_EL0   three instructions: the Cpu this host thread runs, then its field
//   MRS CNTPCT_EL0 / CNTVCT_EL0   rt_ticks (the console's counter and the turbo's), CNTFRQ_EL0 the console's rate
//   the code patches of recomp/patches-mkw*.txt that are on, and its spin waits' back edges (rt_spin_gate)
//   the functions seqwatch.c watches (fnprof_hit), at their first instruction
// Host functions need no patch: the game reaches them through its GOT at synthetic addresses (RT_HOSTFN_BASE), or at
// addresses of the patch page, and each of those now holds two instructions that lead to gn_host_stub.
//
// Guest code runs on the guest's stack with every register its own, x18 too; the host's thread pointer stays in TPIDR_EL0,
// so signals and the host's thread-locals work at any point. A slot of the host's TLS block holds the running Cpu
// (GN_TLS). Entering host code saves all registers into that Cpu, takes the host stack back that gn_enter left (Cpu.gn_sp,
// one per context: a fiber's is its host fiber's) and the host's x18, a platform register (Android's shadow call stack).
// The asynchronous preemption (kernel_preempt.c) gives the core up inside its signal handler: there is no register to
// return to an arbitrary point with, since the game uses x18 as any other.
#include "guest_native.h"

int gn_on;

#if defined(__aarch64__) && defined(__ANDROID__)   // elsewhere: a slot of the C library's thread block for the Cpu is missing
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include "cfg.h"
#include "core/boot/gamelib.h"
#include "guest_native_patches.h"
#include "host.h"
#include "platform/platform.h"

_Static_assert(offsetof(Cpu, gn_sp) == 352 && offsetof(Cpu, gn_x18) == 360 && offsetof(Cpu, gn_tail) == 368, "asm below");

#ifdef __ANDROID__
#define GN_TLS 16   // bionic's TLS_SLOT_APP (slot 2), kept for applications
#else
#error "guest_native.c: this C library's thread block needs a slot for the running Cpu"
#endif
#define XSTR(x) #x
#define STR(x) XSTR(x)

void gn_enter(Cpu *c);
void gn_exit(void);        // the guest's return to RT_RET_HOST
void gn_host_stub(void);   // x17: the host function's guest address, from its slot
void gn_site_stub(void);   // w17: the site's index; the guest's x16 and x17 pushed on its stack

// x16: the Cpu. All but x16, x17, sp and the PC. x0 is used once it is saved.
#define SAVE_REGS                                                                                                  \
    "    stp x0, x1, [x16, #0]\n    stp x2, x3, [x16, #16]\n    stp x4, x5, [x16, #32]\n    stp x6, x7, [x16, #48]\n" \
    "    stp x8, x9, [x16, #64]\n    stp x10, x11, [x16, #80]\n    stp x12, x13, [x16, #96]\n"                        \
    "    stp x14, x15, [x16, #112]\n    stp x18, x19, [x16, #144]\n    stp x20, x21, [x16, #160]\n"                   \
    "    stp x22, x23, [x16, #176]\n    stp x24, x25, [x16, #192]\n    stp x26, x27, [x16, #208]\n"                   \
    "    stp x28, x29, [x16, #224]\n    str x30, [x16, #240]\n"                                                       \
    "    mrs x0, nzcv\n    mrs x1, fpcr\n    str x0, [x16, #272]\n    str x1, [x16, #320]\n"                          \
    "    stp q0, q1, [x16, #512]\n    stp q2, q3, [x16, #544]\n    stp q4, q5, [x16, #576]\n"                         \
    "    stp q6, q7, [x16, #608]\n    stp q8, q9, [x16, #640]\n    stp q10, q11, [x16, #672]\n"                       \
    "    stp q12, q13, [x16, #704]\n    stp q14, q15, [x16, #736]\n    stp q16, q17, [x16, #768]\n"                   \
    "    stp q18, q19, [x16, #800]\n    stp q20, q21, [x16, #832]\n    stp q22, q23, [x16, #864]\n"                   \
    "    stp q24, q25, [x16, #896]\n    stp q26, q27, [x16, #928]\n    stp q28, q29, [x16, #960]\n"                   \
    "    stp q30, q31, [x16, #992]\n"
// The Cpu becomes the thread's running one, the host's x18 is kept in it (a fiber may resume on another thread), and the
// guest's registers come back.
#define LOAD_REGS                                                                                                  \
    "    mrs x0, tpidr_el0\n    str x16, [x0, #" STR(GN_TLS) "]\n    str x18, [x16, #360]\n"                          \
    "    ldr x0, [x16, #272]\n    ldr x1, [x16, #320]\n"                                            \
    "    mrs x2, fpcr\n    cmp x1, x2\n    b.eq 1f\n    msr fpcr, x1\n1:  msr nzcv, x0\n"                             \
    "    ldp q0, q1, [x16, #512]\n    ldp q2, q3, [x16, #544]\n    ldp q4, q5, [x16, #576]\n"                         \
    "    ldp q6, q7, [x16, #608]\n    ldp q8, q9, [x16, #640]\n    ldp q10, q11, [x16, #672]\n"                       \
    "    ldp q12, q13, [x16, #704]\n    ldp q14, q15, [x16, #736]\n    ldp q16, q17, [x16, #768]\n"                   \
    "    ldp q18, q19, [x16, #800]\n    ldp q20, q21, [x16, #832]\n    ldp q22, q23, [x16, #864]\n"                   \
    "    ldp q24, q25, [x16, #896]\n    ldp q26, q27, [x16, #928]\n    ldp q28, q29, [x16, #960]\n"                   \
    "    ldp q30, q31, [x16, #992]\n"                                                                                 \
    "    ldp x0, x1, [x16, #0]\n    ldp x2, x3, [x16, #16]\n    ldp x4, x5, [x16, #32]\n    ldp x6, x7, [x16, #48]\n" \
    "    ldp x8, x9, [x16, #64]\n    ldp x10, x11, [x16, #80]\n    ldp x12, x13, [x16, #96]\n"                        \
    "    ldp x14, x15, [x16, #112]\n    ldp x18, x19, [x16, #144]\n    ldp x20, x21, [x16, #160]\n"                   \
    "    ldp x22, x23, [x16, #176]\n    ldp x24, x25, [x16, #192]\n    ldp x26, x27, [x16, #208]\n"                   \
    "    ldp x28, x29, [x16, #224]\n    ldr x30, [x16, #240]\n"
#define HOST_STACK_BACK "    mov x19, x16\n    ldr x9, [x16, #352]\n    mov sp, x9\n    mov x29, sp\n    ldr x18, [x16, #360]\n"

__asm__(".text\n"
        ".globl gn_enter\n.type gn_enter, %function\n.p2align 4\n"
        "gn_enter:\n"
        "    stp x29, x30, [sp, #-192]!\n"
        "    mov x29, sp\n"
        "    stp x19, x20, [sp, #16]\n    stp x21, x22, [sp, #32]\n    stp x23, x24, [sp, #48]\n"
        "    stp x25, x26, [sp, #64]\n    stp x27, x28, [sp, #80]\n"
        "    stp d8, d9, [sp, #96]\n    stp d10, d11, [sp, #112]\n    stp d12, d13, [sp, #128]\n    stp d14, d15, [sp, #144]\n"
        "    ldr x9, [x0, #352]\n    mrs x10, fpcr\n    stp x9, x10, [sp, #160]\n"   // the outer entry's stack
        "    mov x9, sp\n    str x9, [x0, #352]\n"
        "    mov x16, x0\n"
        LOAD_REGS
        "    ldr x17, [x16, #256]\n    mov sp, x17\n"
        "    ldr x17, [x16, #264]\n    br x17\n"
        ".size gn_enter, .-gn_enter\n"

        ".globl gn_exit\n.type gn_exit, %function\n.p2align 4\n"
        "gn_exit:\n"
        "    mrs x16, tpidr_el0\n    ldr x16, [x16, #" STR(GN_TLS) "]\n"
        SAVE_REGS
        "    mov x0, sp\n    str x0, [x16, #256]\n"
        "    ldr x9, [x16, #352]\n    mov sp, x9\n    ldr x18, [x16, #360]\n"
        "    ldp x9, x10, [sp, #160]\n    str x9, [x16, #352]\n    msr fpcr, x10\n"
        "    ldp x19, x20, [sp, #16]\n    ldp x21, x22, [sp, #32]\n    ldp x23, x24, [sp, #48]\n"
        "    ldp x25, x26, [sp, #64]\n    ldp x27, x28, [sp, #80]\n"
        "    ldp d8, d9, [sp, #96]\n    ldp d10, d11, [sp, #112]\n    ldp d12, d13, [sp, #128]\n    ldp d14, d15, [sp, #144]\n"
        "    ldp x29, x30, [sp], #192\n"
        "    ret\n"
        ".size gn_exit, .-gn_exit\n"

        ".globl gn_host_stub\n.type gn_host_stub, %function\n.p2align 4\n"
        "gn_host_stub:\n"
        "    mrs x16, tpidr_el0\n    ldr x16, [x16, #" STR(GN_TLS) "]\n"
        SAVE_REGS
        "    mov x0, sp\n    str x0, [x16, #256]\n    str x17, [x16, #264]\n"
        HOST_STACK_BACK
        "    mov x0, x19\n    bl rt_dispatch\n"
        "    mov x16, x19\n"
        LOAD_REGS
        "    ldr x17, [x16, #256]\n    mov sp, x17\n"
        "    ret\n"
        ".size gn_host_stub, .-gn_host_stub\n"

        ".globl gn_site_stub\n.type gn_site_stub, %function\n.p2align 4\n"
        "gn_site_stub:\n"
        "    mrs x16, tpidr_el0\n    ldr x16, [x16, #" STR(GN_TLS) "]\n"
        SAVE_REGS
        "    ldp x0, x1, [sp]\n    stp x0, x1, [x16, #128]\n"        // the guest's x16 and x17
        "    add x0, sp, #16\n    str x0, [x16, #256]\n"
        "    mov w1, w17\n"
        HOST_STACK_BACK
        "    mov x0, x19\n    bl gn_site\n"
        "    mov x16, x19\n"
        LOAD_REGS
        "    ldr x17, [x16, #256]\n    sub x17, x17, #16\n    mov sp, x17\n"
        "    ldr x17, [x16, #128]\n    str x17, [sp]\n    ldr x17, [x16, #136]\n    str x17, [sp, #8]\n"
        "    ldr x17, [x16, #368]\n    br x17\n"                     // the stub's tail takes x16 and x17 off the stack
        ".size gn_site_stub, .-gn_site_stub\n");

// ---- sites
enum { K_SVC, K_BRK, K_UDF, K_TICKS, K_SPIN, K_HOOK, K_TPIDR, K_GRID };
typedef struct { uint64_t pc, tail; uint32_t imm; uint8_t kind, reg; } Site;
static Site *sites;
static uint32_t nsites, cap_sites;

// The game leaves out what the last picture's depth hides. main+0x237ea0 (1.8.0) takes that depth from what the GPU wrote: a grid
// of the nearest and farthest depth per tile with the camera it was seen from, and behind it the number of its frame. Of two
// such blocks it takes the one with the last frame's number, else the one with the number before, else none. On the console
// a block with the right number is whole. With fence waits that end at the recording (MKW_FENCE_EARLY) the GPU may be at it
// still, and the game took a grid half written. So the number of a block the GPU has yet to finish is not the one looked
// for: the game goes on to the block before, and without either it leaves nothing out. To wait for the older one instead
// held the frame up for the GPU two frames behind: 24.8 fps against 26.4 in West City on a hot phone (29/12/2026).
#define GRID_NUMBER 5312u
#define GRID_BYTES 0x14d0u
static const struct { uint32_t off, orig; } grid_sites[] = {{0x237fec, 0xb954c2a8u}, {0x2383a0, 0xb954c2a8u}};   // ldr w8, [x21, #5312]
int gn_grid_on(void) {
    static int mode = -1;
    if (mode < 0) mode = rt_knob("DEPTH_GRID", "1");
    return RT_KNOB_ON(mode);
}
static void grid_number(Cpu *c, int older) {
    static uint64_t asked[2], unfinished[2];
    const uint64_t b = c->x[21];
    if (gn_grid_on()) {
        const uint64_t n = __atomic_add_fetch(&asked[older], 1, __ATOMIC_RELAXED);
        if (older && !(n % 1800))
            rt_log("guest native: the depth grid of the last frame unfinished %llu of %llu times, the one before %llu of %llu",
                   (unsigned long long)unfinished[0], (unsigned long long)asked[0], (unsigned long long)unfinished[1], (unsigned long long)n);
        if (mem_early_writer(b, GRID_BYTES)) {
            __atomic_fetch_add(&unfinished[older], 1, __ATOMIC_RELAXED);
            c->x[8] = (uint32_t)~c->x[9];   // not the number looked for
            return;
        }
        if (mem_cache_drop) mem_cache_drop(b, b + GRID_BYTES);
    }
    c->x[8] = LD32(b + GRID_NUMBER);
}

__attribute__((used)) void gn_site(Cpu *c, uint32_t i) {
    const Site *s = &sites[i];
    switch (s->kind) {
    case K_SVC: rt_svc(c, s->imm, s->pc); break;
    case K_TICKS: c->x[s->reg] = rt_ticks(); break;
    case K_SPIN: rt_spin_gate(c, s->pc); break;
    case K_HOOK: fnprof_hit(s->pc, c->x[30], c->x[0]); break;
    case K_TPIDR: c->tpidr = s->reg == 31 ? 0 : c->x[s->reg]; break;   // MSR: the host's own thread pointer stays
    case K_GRID: grid_number(c, (int)s->imm); break;
    case K_BRK: rt_brk(c, s->imm, s->pc);
    default: rt_udf(c, s->pc);
    }
    c->gn_tail = s->tail;
}

// ---- the pool
#define POOL_SIZE (4ull << 20)
#define REACH ((128ll << 20) - 4)
static uint32_t *pool, *at, *pool_end;
static uint32_t *site_veneer;

static void emit(uint32_t w) {
    if (at >= pool_end) rt_fatal("guest native: the stub pool is full");
    *at++ = w;
}

static uint32_t enc_b(const void *from, uint64_t to, int link) {
    const int64_t d = (int64_t)(to - (uint64_t)(uintptr_t)from);
    if (d < -REACH || d > REACH || (d & 3))
        rt_fatal("guest native: branch from %p to %#llx is out of reach", from, (unsigned long long)to);
    return (link ? 0x94000000u : 0x14000000u) | ((uint32_t)(d >> 2) & 0x3ffffffu);
}

static void emit_b(uint64_t to) { emit(enc_b(at, to, 0)); }

static void emit_far(uint32_t **p, void (*fn)(void)) {   // x16 is free wherever a veneer is entered
    uint32_t *w = *p;
    const uint64_t t = (uint64_t)(uintptr_t)fn;
    w[0] = 0x58000050u;   // ldr x16, #8
    w[1] = 0xd61f0200u;   // br x16
    memcpy(w + 2, &t, 8);
    *p = w + 4;
}

static uint32_t new_site(int kind, uint64_t pc, uint32_t imm, int reg) {
    if (nsites == cap_sites) {
        cap_sites = cap_sites ? cap_sites * 2 : 1024;
        if (!(sites = realloc(sites, cap_sites * sizeof *sites))) rt_fatal("guest native: out of memory");
    }
    sites[nsites] = (Site){.pc = pc, .imm = imm, .kind = (uint8_t)kind, .reg = (uint8_t)reg};
    return nsites++;
}

// The call into gn_site: what follows it runs with every register the guest's again.
static void emit_call(uint32_t i) {
    emit(0xa9bf47f0u);                          // stp x16, x17, [sp, #-16]!
    emit(0x52800011u | (i & 0xffff) << 5);      // movz w17, #lo
    emit(0x72a00011u | (i >> 16) << 5);         // movk w17, #hi, lsl #16
    emit_b((uint64_t)(uintptr_t)site_veneer);
    sites[i].tail = (uint64_t)(uintptr_t)at;
    emit(0xa8c147f0u);                          // ldp x16, x17, [sp], #16
}

// The instruction w of address pc, moved into the pool: a PC-relative one is written again for its new place. A direct
// branch's target is looked at once, by *to when it is not NULL (the spin gates send it elsewhere).
static void emit_moved(uint32_t w, uint64_t pc, const uint64_t *to) {
    const uint64_t here = (uint64_t)(uintptr_t)at;
    int64_t d;
    if ((w & 0x7c000000u) == 0x14000000u) {   // b, bl
        d = (int32_t)(w << 6) >> 4;
        emit(enc_b(at, to ? *to : pc + (uint64_t)d, (int)(w >> 31)));
    } else if ((w & 0xff000000u) == 0x54000000u || (w & 0x7e000000u) == 0x34000000u) {   // b.cond, cbz, cbnz
        d = (int64_t)((int32_t)(w << 8) >> 13) * 4;
        const int64_t n = (int64_t)((to ? *to : pc + (uint64_t)d) - here);
        if (n < -(1 << 20) || n >= 1 << 20) {   // over a branch: the inverse condition skips it
            const uint32_t inv = (w & 0xff000000u) == 0x54000000u ? w ^ 1u : w ^ (1u << 24);
            emit((inv & ~(0x7ffffu << 5)) | 2u << 5);
            emit_b(to ? *to : pc + (uint64_t)d);
        } else emit((w & ~(0x7ffffu << 5)) | ((uint32_t)(n >> 2) & 0x7ffffu) << 5);
    } else if ((w & 0x7e000000u) == 0x36000000u) {   // tbz, tbnz
        d = (int64_t)((int32_t)(w << 13) >> 18) * 4;
        const int64_t n = (int64_t)((to ? *to : pc + (uint64_t)d) - here);
        if (n < -(1 << 15) || n >= 1 << 15) {
            emit(((w ^ (1u << 24)) & ~(0x3fffu << 5)) | 2u << 5);
            emit_b(to ? *to : pc + (uint64_t)d);
        } else emit((w & ~(0x3fffu << 5)) | ((uint32_t)(n >> 2) & 0x3fffu) << 5);
    } else if ((w & 0x1f000000u) == 0x10000000u) {   // adr, adrp: the address in full
        const int64_t imm = (int64_t)((int32_t)(w << 8) >> 13) * 4 | (w >> 29 & 3);
        const uint64_t v = w >> 31 ? (pc & ~0xfffull) + ((uint64_t)imm << 12) : pc + (uint64_t)imm;
        for (uint32_t k = 0; k < 4; k++)
            emit((k ? 0xf2800000u : 0xd2800000u) | k << 21 | (uint32_t)(v >> (16 * k) & 0xffff) << 5 | (w & 31));
    } else if ((w & 0x3b000000u) == 0x18000000u) {
        rt_fatal("guest native: literal load at %#llx cannot move", (unsigned long long)pc);
    } else emit(w);
}

static void patch(uint64_t pc, const uint32_t *stub) { *(uint32_t *)(uintptr_t)pc = enc_b((void *)(uintptr_t)pc, (uint64_t)(uintptr_t)stub, 0); }

// mrs xN, tpidr_el0; ldr xN, [xN, #GN_TLS]; ldr xN, [xN, #off]
static void emit_cpu_field(int rt, unsigned off) {
    emit(0xd53bd040u | (uint32_t)rt);
    emit(0xf9400000u | GN_TLS / 8 << 10 | (uint32_t)rt << 5 | (uint32_t)rt);
    emit(0xf9400000u | off / 8 << 10 | (uint32_t)rt << 5 | (uint32_t)rt);
}

static struct { unsigned svc, tls, ticks, brk, sites, spins, hooks, other; } cnt;

static void scan_text(uint64_t lo, uint64_t hi) {
    for (uint64_t pc = lo; pc < hi; pc += 4) {
        const uint32_t w = *(const uint32_t *)(uintptr_t)pc;
        const int rt = (int)(w & 31);
        uint32_t *stub = at;
        if ((w & 0xffe0001fu) == 0xd4000001u) {   // svc
            emit_call(new_site(K_SVC, pc, w >> 5 & 0xffff, 0)), cnt.svc++;
        } else if ((w & 0xffe0001fu) == 0xd4200000u) {   // brk
            emit_call(new_site(K_BRK, pc, w >> 5 & 0xffff, 0)), cnt.brk++;
        } else if ((w & 0xffffffe0u) == 0xd53bd060u || (w & 0xffffffe0u) == 0xd53bd040u) {   // mrs tpidrro_el0, tpidr_el0
            if (rt == 31) continue;
            emit_cpu_field(rt, (w & 0x20u) ? offsetof(Cpu, tpidrro) : offsetof(Cpu, tpidr)), cnt.tls++;
        } else if ((w & 0xffffffe0u) == 0xd53be020u || (w & 0xffffffe0u) == 0xd53be040u) {   // mrs cntpct_el0, cntvct_el0
            if (rt == 31) continue;
            emit_call(new_site(K_TICKS, pc, 0, rt)), cnt.ticks++;
        } else if ((w & 0xffffffe0u) == 0xd53be000u) {   // mrs cntfrq_el0
            emit(0xd2800000u | (RT_TICK_HZ & 0xffff) << 5 | (uint32_t)rt);
            emit(0xf2a00000u | (RT_TICK_HZ >> 16) << 5 | (uint32_t)rt), cnt.ticks++;
        } else if ((w & 0xffffffe0u) == 0xd51bd040u) {   // msr tpidr_el0: the host's own must stay
            emit_call(new_site(K_TPIDR, pc, 0, rt)), cnt.tls++;
        } else continue;
        emit_b(pc + 4);
        patch(pc, stub);
    }
}

static uint64_t module_base(int m) {
    const RtGame *g = rt_game();
    for (int i = 0; i < g->nmodules; i++)
        if (!strcmp(g->modules[i].name, gn_modules[m])) return g->modules[i].base;
    rt_fatal("guest native: no module %s", gn_modules[m]);
}

static uint32_t check_word(uint64_t pc, uint32_t want, const char *what) {
    const uint32_t w = *(const uint32_t *)(uintptr_t)pc;
    if (w != want) rt_fatal("guest native: %s at %#llx: %08x, not %08x", what, (unsigned long long)pc, w, want);
    return w;
}

static void apply_sites(void) {
    const RtGame *g = rt_game();
    for (size_t i = 0; i < sizeof gn_sites / sizeof *gn_sites; i++) {
        const GnPatchSite *s = &gn_sites[i];
        if (!g->patch_on[s->set]) continue;
        const uint64_t pc = module_base(s->module) + s->off;
        check_word(pc, s->orig, "a patched instruction");
        uint32_t w[8];
        for (int k = 0; k < s->n; k++) {
            w[k] = gn_words[s->first + k];
            if (s->page_mask >> k & 1) {   // @page:xN: adrp xN, <patch page>
                const uint32_t imm = (uint32_t)((int64_t)(g->patch_page >> 12) - (int64_t)(pc >> 12)) & 0x1fffff;
                w[k] = 0x90000000u | (imm & 3) << 29 | (imm >> 2) << 5 | w[k];
            }
        }
        cnt.sites++;
        if (s->n == 1) {
            *(uint32_t *)(uintptr_t)pc = w[0];
            continue;
        }
        uint32_t *stub = at;
        for (int k = 0; k < s->n; k++) emit_moved(w[k], pc, NULL);
        emit_b(pc + 4);
        patch(pc, stub);
    }
}

// With fence waits that end at the recording (MKW_FENCE_EARLY, MKW_FENCE_AHEAD) the GPU is one frame further behind than the
// game counts on.
// main+0x244940 (1.8.0) walks its requests for data back from the GPU: one frame after a request it takes the result, and
// here it waited for the whole frame before (memory_early.c). It counts one frame more: the compare of the frame now
// with the request's takes the request's + 1. The added register is not read again on either path.
static const struct { uint32_t off, orig, add; } ahead_sites[] = {
    {0x2449e4, 0xeb0a013fu, 0x9100054au},   // cmp x9, x10: add x10, x10, #1 before
    {0x244b90, 0xeb09011fu, 0x91000529u},   // cmp x8, x9: add x9, x9, #1 before
    {0x244d6c, 0xeb09011fu, 0x91000529u},
};
static void apply_ahead(void) {
    if (!rt_knob("FENCE_AHEAD", "0") && !rt_knob("FENCE_EARLY", "0")) return;
    for (size_t i = 0; i < sizeof ahead_sites / sizeof *ahead_sites; i++) {
        const uint64_t pc = module_base(0) + ahead_sites[i].off;
        check_word(pc, ahead_sites[i].orig, "a frame count's compare");
        uint32_t *stub = at;
        emit(ahead_sites[i].add), emit(ahead_sites[i].orig);
        emit_b(pc + 4);
        patch(pc, stub), cnt.sites++;
    }
}

static void apply_grid(void) {
    for (size_t i = 0; i < sizeof grid_sites / sizeof *grid_sites; i++) {
        const uint64_t pc = module_base(0) + grid_sites[i].off;
        check_word(pc, grid_sites[i].orig, "a depth grid's frame number");
        uint32_t *stub = at;
        emit_call(new_site(K_GRID, pc, (uint32_t)i, 0));
        emit_b(pc + 4);
        patch(pc, stub), cnt.sites++;
    }
}

// A spin wait's back edge: the branch as it was, taken by way of rt_spin_gate.
static void apply_spins(void) {
    for (size_t i = 0; i < sizeof gn_spins / sizeof *gn_spins; i++) {
        const uint64_t base = module_base(gn_spins[i].module), pc = base + gn_spins[i].back, head = base + gn_spins[i].head;
        const uint32_t w = *(const uint32_t *)(uintptr_t)pc;
        uint32_t *stub = at;
        const int always = (w & 0xfc000000u) == 0x14000000u;
        if (!always) {
            const uint64_t taken = (uint64_t)(uintptr_t)(at + 2);
            emit_moved(w, pc, &taken);
            emit_b(pc + 4);
        }
        emit_call(new_site(K_SPIN, head, 0, 0));
        emit_b(head);
        patch(pc, stub), cnt.spins++;
    }
}

static void apply_hooks(void) {
    static uint64_t fn[4096];
    const int n = seqwatch_functions(fn, 4096);
    for (int i = 0; i < n; i++) {
        const uint32_t w = *(const uint32_t *)(uintptr_t)fn[i];
        uint32_t *stub = at;
        emit_call(new_site(K_HOOK, fn[i], 0, 0));
        emit_moved(w, fn[i], NULL);
        emit_b(fn[i] + 4);
        patch(fn[i], stub), cnt.hooks++;
    }
}

static uintptr_t code_lo, code_hi;

int gn_code_range(uintptr_t *lo, uintptr_t *hi) {
    *lo = code_lo, *hi = code_hi;
    return gn_on;
}

int gn_wanted(void) {
    static int v = -1;
    if (v < 0) {
        const char *e = cfg_get("MKW_GUEST_NATIVE");
#ifdef __ANDROID__
        v = !e || !*e || strcmp(e, "0") != 0;
#else
        v = e && *e && strcmp(e, "0") != 0;
#endif
    }
    return v;
}

static void protect(uint64_t lo, uint64_t hi, int prot, const char *what) {
    lo &= ~0xfffull, hi = (hi + 0xfff) & ~0xfffull;
    if (mprotect((void *)(uintptr_t)lo, hi - lo, prot)) rt_fatal("guest native: mprotect of %s failed", what);
}

// Each host function address holds adr x17, . and a branch to a veneer beside it.
static void host_slots(void) {
    static uint64_t a[8192];
    const RtGame *g = rt_game();
    const int n = rt_host_addresses(a, 8192);
    protect(RT_HOSTFN_BASE, RT_HOSTFN_BASE + 0x100000, PROT_READ | PROT_WRITE, "the host function window");
    uint32_t *v = (uint32_t *)(uintptr_t)(RT_HOSTFN_BASE + 0xf0000), *near_ = v;
    emit_far(&v, gn_host_stub);
    uint32_t *ret = v;
    emit_far(&v, gn_exit);
    uint32_t *page = at;   // the patch page's, within its reach
    emit_far(&at, gn_host_stub);
    for (int i = 0; i < n; i++) {
        uint32_t *w = (uint32_t *)(uintptr_t)a[i];
        if (a[i] == RT_RET_HOST) {
            w[0] = enc_b(w, (uint64_t)(uintptr_t)ret, 0);
            continue;
        }
        const int in_page = a[i] - g->patch_page < 0x1000;
        if (!in_page && a[i] - RT_HOSTFN_BASE >= 0x100000)
            rt_fatal("guest native: a host function at %#llx", (unsigned long long)a[i]);
        w[0] = 0x10000011u;   // adr x17, .
        w[1] = enc_b(w + 1, (uint64_t)(uintptr_t)(in_page ? page : near_), 0);
    }
    __builtin___clear_cache((char *)(uintptr_t)RT_HOSTFN_BASE, (char *)(uintptr_t)(RT_HOSTFN_BASE + 0x100000));
    protect(RT_HOSTFN_BASE, RT_HOSTFN_BASE + 0x100000, PROT_READ | PROT_EXEC, "the host function window");
    // the page also holds data the runtime writes at any time
    __builtin___clear_cache((char *)(uintptr_t)g->patch_page, (char *)(uintptr_t)(g->patch_page + 0x1000));
    protect(g->patch_page, g->patch_page + 0x1000, PROT_READ | PROT_WRITE | PROT_EXEC, "the patch page");
}

void gn_install(void) {
    if (!gn_wanted() || gn_on) return;
    const RtGame *g = rt_game();
    if (g->version != GN_VERSION) {
        rt_log("guest native: no patch table for this version of the game: its lifted code runs (MKW_GUEST_NATIVE)");
        return;
    }
    uint64_t t0 = plat_now_ns();
    uint64_t lo[RT_MAX_MODULES], hi[RT_MAX_MODULES], top = 0;
    for (int i = 0; i < g->nmodules; i++) {
        if (!ldr_text_range(g->modules[i].base, &lo[i], &hi[i])) rt_fatal("guest native: %s is not loaded", g->modules[i].name);
        if (hi[i] > top) top = hi[i];
    }
    for (uint64_t p = (g->modules[g->nmodules - 1].base + g->modules[g->nmodules - 1].size + 0x1fffff) & ~0x1fffffull;
         p + POOL_SIZE < lo[0] + (uint64_t)REACH && !pool; p += 0x200000) {
        void *m = mmap((void *)(uintptr_t)p, POOL_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        if (m == (void *)(uintptr_t)p) pool = m;
        else if (m != MAP_FAILED) munmap(m, POOL_SIZE);
    }
    if (!pool) rt_fatal("guest native: no room for the stub pool near the game's code");
    plat_mem_name(pool, POOL_SIZE, "mkw guest native stubs");
    at = pool, pool_end = pool + POOL_SIZE / 4 - 16;
    site_veneer = at;
    emit_far(&at, gn_site_stub);
    for (int i = 0; i < g->nmodules; i++) protect(lo[i], hi[i], PROT_READ | PROT_WRITE, g->modules[i].name);
    apply_sites();
    apply_ahead();
    apply_grid();
    apply_spins();
    for (int i = 0; i < g->nmodules; i++) scan_text(lo[i], hi[i]);
    apply_hooks();
    host_slots();
    for (int i = 0; i < g->nmodules; i++) {
        __builtin___clear_cache((char *)(uintptr_t)lo[i], (char *)(uintptr_t)hi[i]);
        protect(lo[i], hi[i], PROT_READ | PROT_EXEC, g->modules[i].name);
    }
    __builtin___clear_cache((char *)pool, (char *)at);
    protect((uint64_t)(uintptr_t)pool, (uint64_t)(uintptr_t)pool + POOL_SIZE, PROT_READ | PROT_EXEC, "the stub pool");
    code_lo = lo[0], code_hi = top;
    plat_ww_signal();
    __atomic_store_n(&gn_on, 1, __ATOMIC_RELEASE);
    rt_log("guest native: the game's own code runs on this CPU (MKW_GUEST_NATIVE=0: the lifted C): %u SVCs, %u thread pointer "
           "and %u counter reads, %u BRKs, %u patches, %u spin waits, %u watched functions; %zu KiB of stubs, %.1f ms",
           cnt.svc, cnt.tls, cnt.ticks, cnt.brk, cnt.sites, cnt.spins, cnt.hooks, (size_t)((char *)at - (char *)pool) >> 10,
           (double)(plat_now_ns() - t0) / 1e6);
}

// First thing in a signal handler: over the game's code (or a stub half way) x18 is the game's, and host code compiled
// with a shadow call stack would write through it.
void gn_signal(uint64_t pc) {
    if (!gn_on || (pc >= RT_ADDRESS_LIMIT && pc - (uint64_t)(uintptr_t)gn_enter >= 0x800)) return;
    uint64_t tp;
    __asm__("mrs %0, tpidr_el0" : "=r"(tp));
    const Cpu *c = *(Cpu *const *)(uintptr_t)(tp + GN_TLS);
    if (c && c->gn_x18) __asm__ volatile("mov x18, %0" ::"r"(c->gn_x18));
}

void gn_run(Cpu *c) {
    const uint64_t lr = c->x[30];
    c->x[30] = RT_RET_HOST;
    gn_enter(c);
    c->x[30] = lr;
}
#else
void gn_signal(uint64_t pc) { (void)pc; }
int gn_grid_on(void) { return 0; }
void gn_install(void) {}
void gn_run(Cpu *c) { (void)c; }
int gn_wanted(void) { return 0; }
int gn_code_range(uintptr_t *lo, uintptr_t *hi) { return *lo = *hi = 0, 0; }
#endif
