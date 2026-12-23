#include <stdbool.h>
#include <psp2/appmgr.h>
#include <psp2/kernel/processmgr.h>
#include "preload.h"
#include "fusion.h"
#include "reimpl/compat_extra.h"
#include "utils/clocks.h"
#include "utils/dialog.h"
#include "utils/glutil.h"
#include "utils/init.h"
#include "utils/logger.h"
#include "reimpl/saves.h"
#include "vita/credit.h"
#include "vita/shortcut.h"

#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/clib.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <stdlib.h>
#include <string.h>

#include <falso_jni/FalsoJNI.h>
#include <so_util/so_util.h>

#ifndef NDK_PORT
#include "reimpl/controls.h"
#endif

// Memory budget.  With ATTRIBUTE2=12 an app gets about 365 MiB of main RAM:
//   64 MiB newlib (wrapper, asset buffers) + 128 MiB guest heap (compat_extra.c)
//   + ~20 MiB .so/eboot/libc, and vitaGL takes the rest minus VGL_RAM_RESERVE.
// Vita3K does not enforce this limit; real hardware refuses to allocate.
int _newlib_heap_size_user = 64 * 1024 * 1024;

// The game expects the 1 MiB stack of an Android render thread; the default is 256 KiB.
unsigned int sceUserMainThreadStackSize = 1024 * 1024;

#ifdef USE_SCELIBC_IO
int sceLibcHeapSize = 4 * 1024 * 1024;
#endif

#ifndef ABSPACE_MAX_FRAMES
#define ABSPACE_MAX_FRAMES 0
#endif

so_module so_mod;

static bool returned_to_app(void) {
    bool resumed = false;
#ifdef ABSPACE_TOUCH_SCRIPT
    extern int script_resume;
    if (script_resume) { script_resume = 0; return true; }
#endif
    SceAppMgrAppState state;
    memset(&state, 0, sizeof(state));
    if (_sceAppMgrGetAppState(&state, sizeof(state), 0x03650000) < 0) return false;
    for (unsigned i = 0; i < state.systemEventNum; i++) {
        SceAppMgrSystemEvent ev;
        if (sceAppMgrReceiveSystemEvent(&ev) < 0) break;
        if (ev.systemEvent == SCE_APPMGR_SYSTEMEVENT_ON_RESUME) resumed = true;
    }
    return resumed;
}

#if defined(DEBUG_SOLOADER) || defined(ABSPACE_SAMPLER) || defined(ABSPACE_TOUR)
// A hang leaves nothing to look at.  When no frame has come for a while, crash on
// purpose: the Vita's dump then shows where every thread stands.
static volatile unsigned frames_shown;

#ifdef ABSPACE_TOUR
#define HANG_PRINT sceClibPrintf
#define HANG_SECONDS 25
#else
#define HANG_PRINT l_error
#define HANG_SECONDS 90     // time to attach a debugger to the emulator
#endif
// Every return address on the main thread's stack, the outermost first; the innermost ones
// may be left over from earlier calls.
int main(void);
static SceUID the_main;
static void main_thread(void) {
    extern int guest_heap_owner(void);
    SceKernelThreadInfo i = { .size = sizeof(i) };
    const int r = sceKernelGetThreadInfo(the_main, &i);
    HANG_PRINT("MAIN %x: %d status %x wait %x on %x, ran %u us; heap owned by %x\n", (unsigned) the_main, r, (unsigned) i.status, (unsigned) i.waitType,
               (unsigned) i.waitId, (unsigned) i.runClocks, (unsigned) guest_heap_owner());
    // What still changes on its stack
    enum { WORDS = 32768 };
    static uint32_t was[WORDS];
    const uint32_t *const s = (const uint32_t *) (g_main_stack + g_main_stack_size) - WORDS;
    memcpy(was, s, sizeof(was));
    int low = WORDS, high = -1, n = 0;
    for (int round = 0; round < 300; round++) {
        for (int k = 0; k < WORDS; k++) if (s[k] != was[k]) { if (k < low) low = k; if (k > high) high = k; n++; was[k] = s[k]; }
        sceKernelDelayThread(1000);
    }
    HANG_PRINT("MAIN stack: %d changes, words %d to %d below the top\n", n, high < 0 ? 0 : WORDS - low, high < 0 ? 0 : WORDS - high);
    if (high >= 0) for (int k = high + 40 < WORDS - 4 ? high + 40 : WORDS - 4; k >= low; k -= 4)
        HANG_PRINT("MAIN -%d: %08x %08x %08x %08x\n", WORDS - k, (unsigned) s[k], (unsigned) s[k + 1], (unsigned) s[k + 2], (unsigned) s[k + 3]);
}
static void main_stack(void) {
    extern so_module so_mod;
    const uint32_t so = (uint32_t) so_mod.text_base, so_end = so + (uint32_t) so_mod.text_size, own = (uint32_t) (uintptr_t) main & ~0xfffffu;
    char line[200];
    int n = 0, lines = 0;
    for (const uint32_t *p = (const uint32_t *) (g_main_stack + g_main_stack_size) - 1; (uintptr_t) p > g_main_stack && lines < 60; p--) {
        const uint32_t v = *p, at = v & ~1u;
        const bool in_so = at > so + 8 && at < so_end;
        if (!in_so && !(at > own + 8 && at < own + 0x200000)) continue;
        const uint16_t *const h = (const uint16_t *) (uintptr_t) at;        // is there a call in front of it?
        const bool call = v & 1 ? (h[-2] & 0xf800) == 0xf000 || (h[-1] & 0xff80) == 0x4780
                                : !(at & 3) && ((((const uint32_t *) h)[-1] & 0x0f000000) == 0x0b000000 || (((const uint32_t *) h)[-1] & 0x0ffffff0) == 0x012fff30 ||
                                                (((const uint32_t *) h)[-1] & 0xfe000000) == 0xfa000000);
        if (!call) continue;
        n += snprintf(line + n, sizeof(line) - n, " %s%x", in_so ? "so:" : "", (unsigned) (in_so ? at - so : at));
        if (n > 170) { HANG_PRINT("STACK%s\n", line); n = 0; lines++; }
    }
    if (n) HANG_PRINT("STACK%s\n", line);
}

static int hang_watch(SceSize args, void *argp) {
    (void) args; (void) argp;
    unsigned seen = 0;
    for (int quiet = 0; quiet < (seen ? HANG_SECONDS : 35); quiet++) {
        sceKernelDelayThread(1000000);
        if (quiet == 10) { extern void draw_state(void); draw_state(); main_thread(); main_stack(); extern void preload_state(void); preload_state(); }
        if (frames_shown != seen) { seen = frames_shown; quiet = 0; }
    }
    sceClibPrintf("hang_watch: no frame after %u; crashing on purpose\n", seen);
    *(volatile int *) 0 = 0x48414e47;
    return 0;
}
#endif

int main(void) {
    sceIoMkdir(DATA_PATH, 0777);
#ifdef ABSPACE_LOGS
    sceIoMkdir(DATA_PATH "logs", 0777);
    SceUID boot_fd = sceIoOpen(DATA_PATH "logs/boot.txt",
                               SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    if (boot_fd >= 0) {
        static const char marker[] = "wrapper main entered\n";
        sceIoWrite(boot_fd, marker, sizeof(marker) - 1);
        sceIoClose(boot_fd);
    }
#endif
    // The game runs on core 0, workers and audio on 1 and 2. Every half second something of the system takes 4-8 ms of core 0; the main thread may then go on elsewhere.
    sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), SCE_KERNEL_CPU_MASK_USER_ALL);
    SceKernelThreadInfo self = { .size = sizeof(self) };
#if defined(DEBUG_SOLOADER) || defined(ABSPACE_SAMPLER) || defined(ABSPACE_TOUR)
    the_main = sceKernelGetThreadId();
#endif
    if (sceKernelGetThreadInfo(sceKernelGetThreadId(), &self) >= 0) {
        l_info("main thread stack: %u KiB", (unsigned) self.stackSize / 1024);
        guest_heap_main_thread(self.stack, self.stackSize);
    }
#if defined(DEBUG_SOLOADER) || defined(ABSPACE_SAMPLER) || defined(ABSPACE_TOUR)
    SceUID watch = sceKernelCreateThread("hang_watch", hang_watch, 64, 0x1000, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);
    if (watch >= 0) sceKernelStartThread(watch, 0, NULL);
#endif
    soloader_init_all();
    saves_init();
    preload_start();
#ifdef ABSPACE_SAMPLER
    extern void sampler_start(void);
    sampler_start();
#endif
    gl_init();
    credit_check_livearea();

    if (fusion_start(&so_mod, 960, 544) < 0) {
        l_fatal("Fusion startup probe stopped before the frame loop");
#if ABSPACE_MAX_FRAMES > 0
        sceKernelDelayThread(1000000);
        sceKernelExitDeleteThread(0);
#endif
        for (;;) {
            sceKernelDelayThread(1000000);
        }
    }

    int shortcut_wait = 0;
    while (!fusion_should_exit()) {
        // After the PS button or sleep, tell the game as Android does, so that a
        // running level comes back paused.
        if (returned_to_app()) {
#ifdef ABSPACE_TOUR
            sceClibPrintf("RESUMED: somebody left the game and came back\n");
#endif
            clocks_apply();             // not guaranteed to survive sleep
            fusion_background_foreground();
            shortcut_wait = 60;
        }
        if (shortcut_wait > 0) {        // the picture tapped on the LiveArea page, if any
            shortcut_wait--;
            shortcut_poll();
        }
#ifndef NDK_PORT
        controls_poll();
#endif
        if (!fusion_update_frame()) break;
        gl_swap();
#if defined(DEBUG_SOLOADER) || defined(ABSPACE_SAMPLER) || defined(ABSPACE_TOUR)
        frames_shown++;
#endif
        if (ABSPACE_MAX_FRAMES > 0 && fusion_frame_count() >= ABSPACE_MAX_FRAMES) {
            l_info("Probe frame budget reached: %d", fusion_frame_count());
            break;
        }
    }

    fusion_shutdown();
    saves_finish();
    l_info("Wrapper exiting after %d frames", fusion_frame_count());
    sceKernelExitProcess(0);     // also ends worker threads the engine left behind
    return 0;
}

#ifndef NDK_PORT
void controls_handler_key(int32_t keycode, ControlsAction action) {
    // InputDelegator turns Android key events into 1 = pressed, 0 = released.
    fusion_input_key(keycode, 0, action == CONTROLS_ACTION_DOWN ? 1 : 0, 0);
}

void controls_handler_touch(int32_t id, float x, float y, ControlsAction action) {
    int32_t event = 2;
    if (action == CONTROLS_ACTION_DOWN) event = 0;
    else if (action == CONTROLS_ACTION_UP) event = 1;
    fusion_input_touch(event, x, y, id);
}
#endif
