#include <stdbool.h>
#include "utils/stats.h"
#ifdef ABSPACE_TOUCH_SCRIPT
#include <stdio.h>
#include <string.h>
#include <vitaGL.h>
#include "utils/logger.h"
#include <psp2/display.h>
#include <psp2/kernel/clib.h>

#define X(n) volatile unsigned stat_##n;
STATS(X)
#undef X
int stat_main_thread;

extern size_t dlmalloc_footprint(void);
#include <malloc.h>

#ifdef ABSPACE_CHECKS
// Census of every function the game imports: each table entry goes through a small
// counting stub.
#include <kubridge.h>
#include <so_util/so_util.h>
#include <psp2/kernel/sysmem.h>
#define CENSUS_MAX 1400
static struct { const char *name; unsigned count; } census[CENSUS_MAX];
static int census_n;
extern char __executable_start[] __attribute__((weak)), etext[] __attribute__((weak));

void census_wrap(so_default_dynlib *lib, int n) {
    SceUID uid = sceKernelAllocMemBlock("census", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, 0x10000, NULL);
    void *base = NULL;
    if (uid < 0 || sceKernelGetMemBlockBase(uid, &base) < 0) return;
    kuKernelMemProtect(base, 0x10000, KU_KERNEL_PROT_EXEC | KU_KERNEL_PROT_READ | KU_KERNEL_PROT_WRITE);
    uint32_t *p = base;
    uint32_t text = (uint32_t) (uintptr_t) stats_frame & ~0xffffffu;
    for (int i = 0; i < n && census_n < CENSUS_MAX; i++) {
        uint32_t f = (uint32_t) lib[i].func;
        if (f < text || f >= (uint32_t) (uintptr_t) etext || !strcmp(lib[i].symbol, "setjmp")) continue;
        census[census_n].name = lib[i].symbol;
        uint32_t *s = p;
        *p++ = 0xe92d0003;                      // push {r0, r1}
        *p++ = 0xe59f0010;                      // ldr r0, [pc, #16]
        *p++ = 0xe5901000;                      // ldr r1, [r0]
        *p++ = 0xe2811001;                      // add r1, r1, #1
        *p++ = 0xe5801000;                      // str r1, [r0]
        *p++ = 0xe8bd0003;                      // pop {r0, r1}
        *p++ = 0xe59ff000;                      // ldr pc, [pc]
        *p++ = (uint32_t) (uintptr_t) &census[census_n].count;
        *p++ = f;
        lib[i].func = (uintptr_t) s;
        census_n++;
    }
    kuKernelFlushCaches(base, 0x10000);
    l_info("census: %d functions", census_n);
}

// Which code calls memcmp so often?  Counted per call site, printed as offsets into the .so.
extern so_module so_mod;
static struct { uint32_t lr; unsigned n; } callers[256];
void stats_caller(void *lr) {
    if (!STAT_ON_MAIN()) return;
    uint32_t a = (uint32_t) (uintptr_t) lr;
    for (unsigned i = (a >> 1) & 255, k = 0; k < 256; k++, i = (i + 1) & 255) {
        if (callers[i].lr == a) { callers[i].n++; return; }
        if (!callers[i].lr) { callers[i].lr = a; callers[i].n = 1; return; }
    }
}
static void caller_report(unsigned frames) {
    char line[600];
    int n = 0;
    line[0] = 0;
    for (int k = 0; k < 22; k++) {
        int best = 0;
        for (int i = 1; i < 256; i++) if (callers[i].n > callers[best].n) best = i;
        if (!callers[best].n) break;
        n += snprintf(line + n, sizeof(line) - n, " %x=%.1f", (unsigned) (callers[best].lr - so_mod.text_base), (double) callers[best].n / frames);
        callers[best].n = 0;
    }
    for (int i = 0; i < 256; i++) callers[i].n = 0;
    l_info("CALLERS%s", line);
}

static void census_report(unsigned frames) {
    char line[1600];
    int n = 0;
    for (int k = 0; k < 45; k++) {
        int best = -1;
        for (int i = 0; i < census_n; i++) if (census[i].count && (best < 0 || census[i].count > census[best].count)) best = i;
        if (best < 0 || census[best].count < frames / 10) break;
        n += snprintf(line + n, sizeof(line) - n, " %s=%.1f", census[best].name, (double) census[best].count / frames);
        census[best].count = 0;
    }
    for (int i = 0; i < census_n; i++) census[i].count = 0;
    if (n) l_info("CENSUS%s", line);
}

#else
#define census_report(n) ((void) 0)
#define caller_report(n) ((void) 0)
#endif

// One line per level of the tour (tour.lua); NULL starts measuring.
static unsigned lv_frames, lv_missed, lv_worst, lv_update_max, lv_update_us, lv_draw, lv_last, lv_update_last, lv_draw_last;
enum { SETTLE = 30 };                       // frames after a level's start: they are the loading
static unsigned lv_skip, lv_since, lv_vblank;
static uint64_t lv_ran;
static uint64_t ran_of(SceUID thread) {
    SceKernelThreadInfo info = { .size = sizeof(info) };
    return sceKernelGetThreadInfo(thread, &info) >= 0 ? info.runClocks : 0;
}
static uint64_t main_ran(void) { return ran_of(sceKernelGetThreadId()); }
// Where the main thread waited for the drawing one, by return address
unsigned solve_wait_us;
static struct { unsigned who, n, us; } waits[12];
void stats_waited(void *who, unsigned us) {
    const unsigned a = (unsigned) (uintptr_t) who;
    for (int i = 0; i < 12; i++) if (waits[i].who == a || !waits[i].who) { waits[i].who = a; waits[i].n++; waits[i].us += us; return; }
}
// How busy each of the game's three cores was since the last call, in percent
static void core_loads(int load[3]) {
    static uint64_t idle[3], at;
    SceKernelSystemInfo info = { .size = sizeof(info) };
    const uint64_t now = sceKernelGetProcessTimeWide(), span = now - at ? now - at : 1;
    const bool known = sceKernelGetSystemInfo(&info) >= 0;
    for (int i = 0; i < 3; i++) {
        const uint64_t v = known ? *(const uint64_t *) &info.cpuInfo[i].idleClock : 0;
        load[i] = 100 - (int) ((v - idle[i]) * 100 / span);
        idle[i] = v;
    }
    at = now;
}
static unsigned names_before[4];
void stats_level(const char *name) {
    extern unsigned stat_tex_live, stat_tex_count;
    struct mallinfo m = mallinfo();
    unsigned n = lv_frames ? lv_frames : 1;
    const uint64_t ran = main_ran();
#ifdef ABSPACE_TOUR
    extern void step_report(void);
    if (name) step_report();
#ifdef ABSPACE_CALLS
    extern void step_calls_report(unsigned frames);
    if (name) step_calls_report(n);
#endif
    int load[3];
    core_loads(load);
    extern unsigned draw_wait_us, present_us, swap_wait_us;
    extern SceUID draw_thread, render_thread;
    static uint64_t drew, rendered;
    const uint64_t d = ran_of(draw_thread), r = ran_of(render_thread);
    if (name) sceClibPrintf("WAITS main for: drawing %u, solver %u, frame before %u us; draw thread ran %u, render %u, of its time presenting %u us\n",
                            draw_wait_us / n, solve_wait_us / n, swap_wait_us / n, (unsigned) (d - drew) / n, (unsigned) (r - rendered) / n, present_us / n);
    static unsigned names[4];
    const unsigned names_now[4] = { names_before[0] + stat_tree, names_before[1] + stat_tree_placed, names_before[2] + stat_tree_ended, names_before[3] + stat_tree_full };
    if (name) sceClibPrintf("NAMES per 10 frames: searched %u, placed %u, ended %u, full %u\n", (names_now[0] - names[0]) * 10 / n, (names_now[1] - names[1]) * 10 / n,
                            (names_now[2] - names[2]) * 10 / n, (names_now[3] - names[3]) * 10 / n);
    memcpy(names, names_now, sizeof(names));
    for (int i = 0; i < 12; i++) if (name && waits[i].us / n) sceClibPrintf("WAIT %x n=%u us=%u\n", waits[i].who, waits[i].n * 100 / n, waits[i].us / n);
    memset(waits, 0, sizeof(waits));
    drew = d; rendered = r;
    draw_wait_us = present_us = swap_wait_us = solve_wait_us = 0;
    if (name) sceClibPrintf("CORES %s %d%% %d%% %d%%\n", name, load[0], load[1], load[2]);
    if (name) sceClibPrintf("%s frames=%u missed=%u worst=%.1fms cpu=%.2f fps=%.1f repeats=%d\n", name, lv_frames, lv_missed,
                            lv_worst / 1000.0, (ran - lv_ran) / 1000.0 / n, lv_frames * 1e6 / (STAT_NOW() - lv_since), (int) (sceDisplayGetVcount() - lv_vblank - lv_frames));
#endif
    (void) ran;
    if (!name) lv_skip = SETTLE;
    if (name) l_info("%s frames=%u missed=%u worst=%.1fms update=%.1f/%.1fms draws=%u textures=%u/%uK guest=%uK host=%uK", name,
                     lv_frames, lv_missed, lv_worst / 1000.0, lv_update_us / 1000.0 / n, lv_update_max / 1000.0, lv_draw / n,
                     stat_tex_count, stat_tex_live / 1024, (unsigned) dlmalloc_footprint() / 1024, (unsigned) m.uordblks / 1024);
    lv_frames = lv_missed = lv_worst = lv_update_max = lv_update_us = lv_draw = 0;
}

static void level_frame(void) {
    unsigned now = STAT_NOW(), dt = now - lv_last, up = stat_update_us - lv_update_last, dr = stat_draw - lv_draw_last;
    lv_last = now; lv_update_last = stat_update_us; lv_draw_last = stat_draw;
#ifdef ABSPACE_TOUR
    if (dt > 200000 && dt < 60000000) sceClibPrintf("LOAD %u ms\n", dt / 1000);
#endif
    if (lv_skip) {
        if (--lv_skip) return;
        lv_since = now;
        lv_vblank = sceDisplayGetVcount();
        lv_ran = main_ran();
        int load[3];
        core_loads(load);
        return;
    }
    if (dt > 25000) lv_missed++;
#ifdef ABSPACE_TOUR
    extern unsigned draw_wait_us, swap_wait_us;
    static unsigned waits_were[3];
    static uint64_t ran_was;
    const uint64_t ran = main_ran();
    const unsigned w[3] = { draw_wait_us, solve_wait_us, swap_wait_us };
    if (dt > 25000 && lv_missed < 12) sceClibPrintf("MISS at %u ms: %u us, ran %u, waiting for drawing %u, solver %u, frame before %u\n", (now - lv_since) / 1000, dt, (unsigned) (ran - ran_was),
                                                    w[0] - waits_were[0], w[1] - waits_were[1], w[2] - waits_were[2]);
    for (int i = 0; i < 3; i++) waits_were[i] = w[i];
    ran_was = ran;
#endif
    if (dt > lv_worst) lv_worst = dt;
    if (up < 5000000u) { lv_update_us += up; if (up > lv_update_max) lv_update_max = up; }
    if (dr < 5000u) lv_draw += dr;
    lv_frames++;
}

void stats_frame(void) {
    level_frame();
    static unsigned frames, start;
    if (!stat_main_thread) { stat_main_thread = sceKernelGetThreadId(); start = STAT_NOW(); }
    frames++;
    if (STAT_NOW() - start < 5000000u) return;
    char line[1024];
    int n = 0;
#define X(s) { unsigned v = __atomic_exchange_n(&stat_##s, 0, __ATOMIC_RELAXED); \
    if (v) n += snprintf(line + n, sizeof(line) - n, " " #s "=%.1f", (double) v / frames); }
    names_before[0] += stat_tree; names_before[1] += stat_tree_placed; names_before[2] += stat_tree_ended; names_before[3] += stat_tree_full;
    STATS(X)
#undef X
    l_info("STATS frames=%u%s", frames, line);
    struct mallinfo m = mallinfo();
    l_info("STATMEM guest=%uK host_used=%uK host_arena=%uK vram_free=%uK ram_free=%uK phycont_free=%uK",
           (unsigned) dlmalloc_footprint() / 1024, (unsigned) m.uordblks / 1024, (unsigned) m.arena / 1024,
           (unsigned) vglMemFree(VGL_MEM_VRAM) / 1024, (unsigned) vglMemFree(VGL_MEM_RAM) / 1024,
           (unsigned) vglMemFree(VGL_MEM_SLOW) / 1024);
    census_report(frames);
    caller_report(frames);
    frames = 0;
    start = STAT_NOW();
}
#endif
