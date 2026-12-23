// Profiler for a real Vita (-DABSPACE_SAMPLER=ON only): stops the main thread about a
// thousand times a second, notes where it is, and writes every 16 s of it to
// logs/boot1.log to boot6.log.  Read with _analysis/vita/prof.py.
#ifdef ABSPACE_SAMPLER
#include "utils/logger.h"
#include <psp2/io/fcntl.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <so_util/so_util.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

extern so_module so_mod;
int sceKernelSuspendThreadForVM(SceUID thread);
int sceKernelResumeThreadForVM(SceUID thread);
int sceKernelGetThreadContextForVM(SceUID thread, void *cpu, void *vfp);

// pc, lr, return addresses on the stack, Lua functions; frame, time, outermost return addresses
enum { MOST = 16000, STACK = 10, NAMES = 14, OUTER = 16, WORDS = 40 };
unsigned sampler_frame;
static uint32_t (*samples)[WORDS];
static SceUID main_thread;
static uint32_t stack_top;

// The Lua functions being run: [0] a C function on top, [1..3] the Lua ones below it.
// Lua 5.1: lua_State.ci at 20, base_ci at 40; CallInfo is 24 bytes with func at 4.
uint32_t sampler_lua;                               // lua_State, set by the bridge
static bool sane(uint32_t p) { return p >= 0x85000000u && p < 0x90000000u && !(p & 3); }
#define W(p, o) (*(uint32_t *) ((p) + (o)))

static void lua_where(uint32_t *o) {
    uint32_t L = sampler_lua;
    if (!sane(L)) return;
    uint32_t ci = W(L, 20), end = W(L, 40);
    if (!sane(ci) || !sane(end)) return;
    for (int k = 1; ci > end && k < 4; ci -= 24) {
        uint32_t f = W(ci, 4);
        if (!sane(f)) return;
        uint32_t c = W(f, 0);
        if (!sane(c)) return;
        if (*(uint8_t *) (c + 6)) { if (k == 1 && !o[0]) o[0] = W(c, 16); }
        else o[k++] = W(c, 16);
    }
}

static void write_names(SceUID fd, int n) {
    static uint32_t seen[1024];
    int m = 0;
    for (int i = 0; i < n; i++)
        for (int k = STACK + 1; k < NAMES; k++) {
            uint32_t p = samples[i][k];
            int j = 0;
            while (j < m && seen[j] != p) j++;
            if (j < m || m == 1024 || !sane(p)) continue;
            seen[m++] = p;
            struct { uint32_t p, line, size; char name[52]; } r = { p, W(p, 60), W(p, 44), "" };
            uint32_t src = W(p, 32);
            if (sane(src)) strncpy(r.name, (char *) src + 16, sizeof(r.name) - 1);
            sceIoWrite(fd, &r, sizeof(r));
        }
}

int sampler_run(SceSize args, void *argp) {
    (void) args; (void) argp;
    static uint32_t cpu[128] __attribute__((aligned(16))), vfp[256] __attribute__((aligned(16)));
    const uint32_t lo = so_mod.text_base, hi = lo + so_mod.text_size;
    const uint32_t own = (uint32_t) (uintptr_t) &sampler_run & ~0xfffffu;
    int bad = 0;
    // Both structures start with their size, which no header gives: look for it.
    int cs = 0, vs = 0, first = 0;
    int s0 = sceKernelSuspendThreadForVM(main_thread);
    for (int c = 0x40; c <= 0x140 && !vs; c += 4)
        for (int v = 0; v <= 0x240; v += 4) {
            cpu[0] = c; vfp[0] = v;
            int e = sceKernelGetThreadContextForVM(main_thread, cpu, v ? vfp : NULL);
            if (!first) first = e;
            if (e >= 0) { cs = c; vs = v ? v : -1; break; }
            if (e != first && !cs) cs = -c;             // another complaint: a step nearer
        }
    if (s0 >= 0) sceKernelResumeThreadForVM(main_thread);
    sceClibPrintf("sampler: suspend %x, sizes %d %d, first error %x\n", s0, cs, vs, first);
    for (int i = 0; i < 24; i += 4) sceClibPrintf("sampler: [%d] %08x %08x %08x %08x\n", i, cpu[i], cpu[i + 1], cpu[i + 2], cpu[i + 3]);
    if (!vs) return 0;
    // r13 to r15 follow each other; find them by the stack's address
    int sp_at = 0;
    for (int i = 1; i < cs / 4 && !sp_at; i++) if (cpu[i] < stack_top && cpu[i] > stack_top - 0x100000 && cpu[i] % 8 == 0 && i >= 13) sp_at = i;
    sceClibPrintf("sampler: sp in word %d\n", sp_at);
    if (!sp_at) return 0;
    // The first rounds are the start of the game.  It ends by itself: closing the game while
    // its thread is suspended once took the whole Vita down.
    for (int round = 1; round <= 6; round++) {
        int n = 0;
        while (n < MOST) {
            sceKernelDelayThread(900 + (rand() & 127));
            int s = sceKernelSuspendThreadForVM(main_thread);
            cpu[0] = cs; vfp[0] = vs;
            int g = s < 0 ? s : sceKernelGetThreadContextForVM(main_thread, cpu, vs > 0 ? vfp : NULL);
            uint32_t *o = samples[n];
            if (g >= 0) {
                memset(o, 0, sizeof(*samples));
                o[0] = cpu[sp_at + 2];
                o[1] = cpu[sp_at + 1];
                uint32_t sp = cpu[sp_at];
                o[NAMES] = sampler_frame;
                o[NAMES + 1] = sceKernelGetProcessTimeLow();
                int k = 2, at = OUTER;
                for (int i = 0; i < 4000 && sp + i * 4 < stack_top && sp > stack_top - 0x200000; i++) {
                    uint32_t v = ((uint32_t *) sp)[i];
                    if ((v >= lo && v < hi) || (v - own < 0x300000u && (v & 1))) {
                        if (k < STACK && i < 160) o[k++] = v;
                        o[at] = v;                      // the last ones stay, around `at`
                        if (++at == WORDS) at = OUTER;
                    }
                }
                o[STACK] = 0;
                uint32_t turn[WORDS - OUTER];           // oldest first
                for (int i = 0; i < WORDS - OUTER; i++) turn[i] = o[OUTER + (at - OUTER + i) % (WORDS - OUTER)];
                memcpy(o + OUTER, turn, sizeof(turn));
            }
            if (g >= 0) lua_where(o + STACK);
            if (s >= 0) sceKernelResumeThreadForVM(main_thread);
            if (g < 0) { if (++bad > 20) { sceClibPrintf("sampler: not possible here\n"); return 0; } continue; }
            n++;
        }
        char path[] = DATA_PATH "logs/boot1.log";
        path[sizeof(path) - 6] = (char) ('0' + round);
        SceUID fd = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
        uint32_t head[5] = { 0x504d5353, lo, (uint32_t) (uintptr_t) &sampler_run, WORDS, n };
        sceIoWrite(fd, head, sizeof(head));
        sceIoWrite(fd, samples, sizeof(*samples) * n);
        write_names(fd, n);
        sceIoClose(fd);
        sceClibPrintf("sampler: %d samples written\n", n);
    }
    sceClibPrintf("sampler: finished, safe to close\n");
    return 0;
}

void sampler_start(void) {
    SceKernelThreadInfo t = { .size = sizeof(t) };
    main_thread = sceKernelGetThreadId();
#ifdef ABSPACE_SAMPLE_DRAW
    extern SceUID draw_thread;                      // see draw.c
    for (int i = 0; i < 200 && draw_thread < 0; i++) sceKernelDelayThread(10000);     // it says so when it runs
    if (draw_thread >= 0) main_thread = draw_thread;
#endif
    sceKernelGetThreadInfo(main_thread, &t);
    stack_top = (uint32_t) (uintptr_t) t.stack + t.stackSize;
    samples = malloc(sizeof(*samples) * MOST);
    SceUID th = sceKernelCreateThread("sampler", sampler_run, 64, 0x4000, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);
    if (samples && th >= 0) sceKernelStartThread(th, 0, NULL);
}
#endif
