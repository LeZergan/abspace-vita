// The engine's drawing on another core.
//
// While the scripts draw, they mostly call some fifteen functions of the engine that only
// draw: the background, the objects, particles, single sprites, texts.  Those are noted here
// with their arguments and run in the same order by a thread of their own, which turns them
// into vertices and OpenGL calls (glqueue.c takes those to a third core), while the scripts
// go on.  A script's call of anything else waits until the thread is idle, as does the end
// of the drawing: so the thread never runs together with something that changes the level,
// the camera or the pictures.
//
// When time is short, the end of the drawing does not wait either: the end of the frame is
// noted as well, and this thread goes on to the next frame's physics, which only deals with
// bodies.  It waits before the new places go to the objects, or at whatever comes first that
// the drawing might see: a script's call, input, an event (see draw_late below).
#include "draw.h"
#include "lookup.h"
#include "physics.h"
#include "reimpl/compat_extra.h"
#include "utils/logger.h"
#include "utils/stats.h"

#include <psp2/kernel/threadmgr.h>
#include <pthread.h>
#include <string.h>

#define AT(p, off, type) (*(__typeof__(type) *) ((uint8_t *) (p) + (off)))

typedef struct { void (*run)(const uint32_t *a); uint32_t words, a[]; } Command;
enum { WORDS = 32 * 1024, MOST = 1024, STACK = DRAW_STACK };
static uint32_t ring[WORDS] __attribute__((aligned(64)));
bool draw_open;
uint8_t *draw_capture;
uint32_t draw_harmless;
uint32_t draw_asked, draw_done __attribute__((aligned(64)));
static uint32_t shown __attribute__((aligned(64)));
static int asleep, waiting;
static SceUID more = -1, idle = -1;
static uint32_t mode;
static bool running;

#if defined(ABSPACE_TOUR) || defined(ABSPACE_SAMPLER)
SceUID draw_thread = -1;
#endif
#ifdef ABSPACE_CHECKS
static uint8_t *drawn_scene, *watched_gfx;
#endif
#ifdef ABSPACE_TOUR
#include <psp2/kernel/processmgr.h>
unsigned draw_wait_us;                              // see stats.c
extern void stats_waited(void *who, unsigned us);
#endif

#if defined(DEBUG_SOLOADER) || defined(ABSPACE_TOUR)
#ifdef ABSPACE_TOUR
#define STATE_PRINT sceClibPrintf
#else
#define STATE_PRINT l_error
#endif
static const void *volatile draw_doing;
void draw_state(void) {                             // for a hang, see main.c
    extern int sceClibPrintf(const char *, ...);
    extern void glqueue_state(void);
    STATE_PRINT("draw: open %d, asked %u shown %u done %u, asleep %d waiting %d, watching %d, runs %p\n", draw_open, (unsigned) draw_asked,
                  (unsigned) shown, (unsigned) draw_done, asleep, waiting, (int) draw_watching, draw_doing);
    glqueue_state();
}
#define DOING(what) (draw_doing = (const void *) (what))
#else
#define DOING(what) (void) 0
#endif

bool draw_on_thread(void) { return (uintptr_t) __builtin_frame_address(0) - g_draw_stack < STACK; }

static void run_simple(const uint32_t *a);
static void *drawer(void *unused) {
    (void) unused;
    sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), SCE_KERNEL_CPU_MASK_USER_1 | SCE_KERNEL_CPU_MASK_USER_2);
    sceKernelChangeThreadPriority(sceKernelGetThreadId(), 0x10000100);
    __asm__ volatile("vmsr fpscr, %0" :: "r"(mode));
    g_draw_stack = (uintptr_t) __builtin_frame_address(0) + 1024 - STACK;
#if defined(ABSPACE_TOUR) || defined(ABSPACE_SAMPLER)
    draw_thread = sceKernelGetThreadId();
#endif
    uint32_t at = 0;
    for (;;) {
        while (at == __atomic_load_n(&shown, __ATOMIC_ACQUIRE)) {
            __atomic_store_n(&asleep, 1, __ATOMIC_SEQ_CST);
            if (at != __atomic_load_n(&shown, __ATOMIC_SEQ_CST)) { __atomic_store_n(&asleep, 0, __ATOMIC_SEQ_CST); break; }
            sceKernelWaitSema(more, 1, NULL);
        }
        const Command *const c = (const Command *) &ring[at % WORDS];
        DOING(c->run == run_simple ? (void *) c->a[0] : (void *) c->run);
        if (c->run) c->run(c->a);
        DOING(NULL);
        at += c->words;
        __atomic_store_n(&draw_done, at, __ATOMIC_SEQ_CST);
        if (at == __atomic_load_n(&shown, __ATOMIC_ACQUIRE) && __atomic_load_n(&waiting, __ATOMIC_SEQ_CST) && __atomic_exchange_n(&waiting, 0, __ATOMIC_SEQ_CST))
            sceKernelSignalSema(idle, 1);
    }
    return NULL;
}

static void hand_over(void) {
    if (shown == draw_asked) return;
    __atomic_store_n(&shown, draw_asked, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&asleep, __ATOMIC_SEQ_CST) && __atomic_exchange_n(&asleep, 0, __ATOMIC_SEQ_CST)) sceKernelSignalSema(more, 1);
}

static inline bool at_work(void) { return draw_asked != __atomic_load_n(&draw_done, __ATOMIC_ACQUIRE); }

#ifdef ABSPACE_CHECKS
static void watched(void);
#define WATCHED() do { if (draw_watching) watched(); } while (0)
#else
#define WATCHED() (void) 0
#endif

#ifdef ABSPACE_TOUR
static void sync_now(void);
void draw_sync(void) {
    if (!draw_busy()) return;
    WATCHED();
    const unsigned t = sceKernelGetProcessTimeLow();
    sync_now();
    const unsigned us = sceKernelGetProcessTimeLow() - t;
    draw_wait_us += us;
    stats_waited(__builtin_return_address(0), us);
}
static void sync_now(void) {
#else
void draw_sync(void) {
    if (!draw_busy()) return;
    WATCHED();
#endif
    if (!at_work()) return;
    hand_over();
    while (at_work()) {
        __atomic_store_n(&waiting, 1, __ATOMIC_SEQ_CST);
        if (__atomic_load_n(&draw_done, __ATOMIC_SEQ_CST) == draw_asked) {
            if (!__atomic_exchange_n(&waiting, 0, __ATOMIC_SEQ_CST)) sceKernelWaitSema(idle, 1, NULL);     // its signal is on the way
            break;
        }
        sceKernelWaitSema(idle, 1, NULL);
    }
}

uint32_t *draw_note(void (*run)(const uint32_t *a), uint32_t words) {
    words += sizeof(Command) / 4;
    const uint32_t left = WORDS - draw_asked % WORDS;
    if (draw_asked - __atomic_load_n(&draw_done, __ATOMIC_ACQUIRE) > WORDS - 2 * MOST) draw_sync();
    if (left < MOST + 8) {                          // never across the end
        Command *const gap = (Command *) &ring[draw_asked % WORDS];
        gap->run = NULL;
        gap->words = left;
        draw_asked += left;
    }
    Command *const c = (Command *) &ring[draw_asked % WORDS];
    c->run = run;
    c->words = words;
    draw_asked += words;
    return c->a;
}

// Waking the thread takes a system call: not for every sprite.
void draw_noted(bool much) { if (much || draw_asked - shown >= 96) hand_over(); }

static inline bool take(void) { return draw_open && guest_on_main_thread(); }

void draw_end(void) {
    if (!draw_open) return;
    draw_sync();
    draw_open = false;
}

// ---- Strings: like the engine's std::string, not to be shared (owners -1): whoever keeps it copies it
typedef struct { uint32_t length, room; int32_t owners; char text[]; } Text;
static uint32_t text_words(uint32_t length) { return (sizeof(Text) + length + 4) / 4; }
static void text_put(uint32_t *to, const char *s, uint32_t length) {
    Text *const t = (Text *) to;
    t->length = t->room = length;
    t->owners = -1;
    memcpy(t->text, s, length);
    t->text[length] = 0;
}
static uint32_t length_of(const char *s) { return AT(s, -12, const uint32_t); }

// ---- Functions with a scene and at most one plain argument
enum { SIMPLE = 11, BACKGROUND = 0, FOREGROUND = 1 };
static const struct { uint32_t at, code[2]; bool much; } simple[SIMPLE] = {
    { 0x86200, { 0xee071a90, 0xe5902194 }, true },          // drawBackgroundNative
    { 0x8585c, { 0xe92d4ff0, 0xed2d8b10 }, true },          // drawForeground
    { 0x716a4, { 0xe92d4ff0, 0xed2d8b0e }, true },          // drawGameNative
    { 0x5a9f8, { 0xe5d020f8, 0xe92d4008 }, true },          // particles behind
    { 0x5aa38, { 0xe5d020f8, 0xe92d4008 }, true },          // and in front
    { 0x5aadc, { 0xe92d4038, 0xe1a04000 }, true },          // trajectory
    { 0x59ae8, { 0xe1a01000, 0xe5900088 }, true },          // particles of the menus
    { 0x5a758, { 0xe92d4010, 0xe1a04000 }, false },         // clearAimingAid
    { 0x596a0, { 0xe5c012f4, 0xe12fff1e }, false },         // enableAimingAid
    { 0x59708, { 0xe590007c, 0xe92d4010 }, false },         // native_setAlpha
    { 0x59ac8, { 0xe590007c, 0xe92d4010 }, false },         // setSaturation
};
typedef void (*Simple)(uint8_t *scene, uint32_t a);
static Simple simple_original[SIMPLE];

// What two of them ask the scripts for: screen.x, screen.y and deviceModel, read beforehand
struct { uint32_t w, h; const char *model; } draw_view;
uint32_t draw_to[5];                                        // for the stubs below
typedef float (*Field)(void *table) __attribute__((pcs("aapcs-vfp")));
static void (*screen_table)(void *table, void *lua), (*table_done)(void *table), (*device_model)(const char **s, void *lua);
static Field field_x, field_y;

static void look(uint8_t *scene, uint32_t *to) {
    void *const lua = AT(AT(scene, 140, uint8_t *), 12, void *);
    static const char *model;
    static float x, y;
    static uint32_t at[2];
    uint32_t table[16];
    screen_table(table, lua);
    x = field_x(table);
    y = field_y(table);
    table_done(table);
    if (!model) device_model(&model, lua);
    memcpy(at, &x, 4); memcpy(at + 1, &y, 4);
    to[0] = at[0]; to[1] = at[1]; to[2] = (uint32_t) (uintptr_t) model;
}

static void run_simple(const uint32_t *a) { ((Simple) (uintptr_t) a[0])((uint8_t *) (uintptr_t) a[1], a[2]); }
static void run_looking(const uint32_t *a) { memcpy(&draw_view, a + 3, 12); run_simple(a); }

static void simple_call(int i, uint8_t *scene, uint32_t arg) {
#ifdef ABSPACE_CHECKS
    if (i == 2) drawn_scene = scene;
#endif
    const bool looks = i <= FOREGROUND;
    if (!take()) {
        if (looks && guest_on_main_thread()) look(scene, (uint32_t *) &draw_view);
        simple_original[i](scene, arg);
        return;
    }
    uint32_t *const a = draw_note(looks ? run_looking : run_simple, looks ? 6 : 3);
    a[0] = (uint32_t) (uintptr_t) simple_original[i];
    a[1] = (uint32_t) (uintptr_t) scene;
    a[2] = arg;
    if (looks) look(scene, a + 3);
    draw_noted(simple[i].much);
}
#define SIMPLE_AT(i) static void simple_##i(uint8_t *scene, uint32_t a) { simple_call(i, scene, a); }
SIMPLE_AT(0) SIMPLE_AT(1) SIMPLE_AT(2) SIMPLE_AT(3) SIMPLE_AT(4) SIMPLE_AT(5) SIMPLE_AT(6) SIMPLE_AT(7) SIMPLE_AT(8) SIMPLE_AT(9) SIMPLE_AT(10)
static const Simple simple_to[SIMPLE] = { simple_0, simple_1, simple_2, simple_3, simple_4, simple_5, simple_6, simple_7, simple_8, simple_9, simple_10 };

__attribute__((naked)) static void at_background(void) {    // sp + 48 and 52: the size; sp + 60: a string, the model
    __asm__("ldr    ip, =draw_view\n"
        "ldr    r0, [ip]\n"
        "ldr    r1, [ip, #4]\n"
        "str    r0, [sp, #48]\n"
        "str    r1, [sp, #52]\n"
        "ldr    r1, [ip, #8]\n"
        "add    r0, sp, #60\n"
        "mov    r2, r7\n"
        "ldr    ip, =draw_to\n"
        "ldr    ip, [ip]\n"
        "blx    ip\n"
        "ldr    ip, =draw_to\n"
        "ldr    pc, [ip, #4]\n"
        ".ltorg\n");
}
__attribute__((naked)) static void at_foreground(void) {
    __asm__("ldr    ip, =draw_view\n"
        "vldr   s23, [ip]\n"
        "vldr   s24, [ip, #4]\n"
        "ldr    r6, [ip, #8]\n"
        "ldr    ip, =draw_to\n"
        "ldr    pc, [ip, #8]\n"
        ".ltorg\n");
}

// ---- The level's objects: lists of names, each looked up in the map of all objects
static uint8_t **(*object_original)(uint8_t *map, const uint8_t *const *name);
uint32_t object_to[2] __attribute__((used));
// Null: not to be drawn, as the engine finds by comparing with two names
__attribute__((used)) uint8_t *drawn_object(uint8_t *map, const uint8_t *const *name) {
    static const char apart[] = "BLOCK_SENSOR_GRAVITATION_BOX_1";
    void *const root = AT(map, 8, void *);
    uint8_t *const node = root ? tree_get_placed(root, name) : NULL;
    uint8_t *const object = node ? AT(node, 20, uint8_t *) : *object_original(map, name);
    const char *const kind = AT(object, 72, const char *);
    const bool skip = AT(kind, -12, const uint32_t) == 30 && !memcmp(kind, apart, 29) && (kind[29] == '1' || kind[29] == '2');
#ifdef ABSPACE_CHECKS
    static unsigned n, bad;
    if (*object_original(map, name) != object || skip != (!strcmp(kind, apart) || !strcmp(kind, "BLOCK_SENSOR_GRAVITATION_BOX_2"))) bad++;
    if (!(++n % 20000)) l_info("OBJECTTEST objects %u bad %u", n, bad);
#endif
    return skip ? NULL : object;
}
__attribute__((naked)) static void at_object(void) {        // wants it in r5, and its kind in r4
    __asm__("bl     drawn_object\n"
        "ldr    ip, =object_to\n"
        "mov    r5, r0\n"
        "add    r4, r0, #72\n"
        "cmp    r0, #0\n"
        "ldrne  pc, [ip]\n"
        "ldr    pc, [ip, #4]\n"
        ".ltorg\n");
}

// ---- The pieces of a background's layer, see sprites.c
uint32_t pieces_to[2] __attribute__((used));
__attribute__((naked)) static void at_pieces(void) {        // r6: the scene, r5: the layer, r4: the drawing state
    __asm__("sub    sp, sp, #48\n"
        "vstmia sp, {s17-s27}\n"
        "mov    r0, r6\n"
        "mov    r1, r5\n"
        "mov    r2, r4\n"
        "mov    r3, sp\n"
        "bl     drawn_pieces\n"
        "add    sp, sp, #48\n"
        "ldr    r3, [r5, #88]\n"
        "mov    r8, sl\n"
        "mov    r9, sl\n"
        "ldr    ip, =pieces_to\n"
        "cmp    r0, #0\n"
        "ldrne  pc, [ip]\n"
        "ldr    pc, [ip, #4]\n"
        ".ltorg\n");
}

// ---- useFont(name)
static void (*font_original)(uint8_t *res, const char **name);
static void run_font(const uint32_t *a) {
    const char *name = ((const Text *) (a + 1))->text;
    font_original((uint8_t *) (uintptr_t) a[0], &name);
}
static void font(uint8_t *self, const char **name) {
    const uint32_t n = length_of(*name);
    if (!take() || n > 256) { if (take()) draw_sync(); font_original(self + 24, name); return; }
    uint32_t *const a = draw_note(run_font, 1 + text_words(n));
    a[0] = (uint32_t) (uintptr_t) self + 24;
    text_put(a + 1, *name, n);
    draw_noted(false);
}

// ---- drawString(group, text, x, y [, align, align])
typedef struct { union { float n; uint32_t raw; const uint8_t *s; } v; int tt; } Value;
enum { NUMBER = 3, STRING = 4 };
static int (*string_original)(uint8_t *self, uint8_t *state);
static void (*string_draw)(uint8_t *res, const char **group, const char **text, uint32_t x, uint32_t y, int v, int h);
static void (*alignment)(int *vh, const char *name);
static void run_string(const uint32_t *a) {
    const char *group = ((const Text *) (a + 5))->text, *text = ((const Text *) (a + 5 + text_words(((const Text *) (a + 5))->length)))->text;
    string_draw((uint8_t *) (uintptr_t) a[0], &group, &text, a[1], a[2], (int) a[3], (int) a[4]);
}
static int string(uint8_t *self, uint8_t *state) {
    if (!take()) return string_original(self, state);
    uint8_t *const L = AT(state, 8, uint8_t *);
    const Value *const v = AT(L, 12, const Value *);
    const int n = AT(L, 8, const Value *) - v;
    bool plain = n >= 4 && n <= 6 && v[0].tt == STRING && v[1].tt == STRING && v[2].tt == NUMBER && v[3].tt == NUMBER &&
                 (n < 5 || v[4].tt == STRING) && (n < 6 || v[5].tt == STRING) && AT(self, 24 + 52, void *);
    // The engine takes both as C strings: up to the first 0
    const char *const group = (const char *) v[0].v.s + 16, *const text = (const char *) v[1].v.s + 16;
    const uint32_t ng = plain ? strlen(group) : 0, nt = plain ? strlen(text) : 0;
    if (!plain || ng + nt > 2048) { draw_sync(); return string_original(self, state); }
    int vh[2] = { 0, 0 };
    if (n > 4) alignment(vh, (const char *) v[4].v.s + 16);
    if (n > 5) alignment(vh, (const char *) v[5].v.s + 16);
    uint32_t *const a = draw_note(run_string, 5 + text_words(ng) + text_words(nt));
    a[0] = (uint32_t) (uintptr_t) self + 24;
    a[1] = v[2].v.raw; a[2] = v[3].v.raw; a[3] = vh[0]; a[4] = vh[1];
    text_put(a + 5, group, ng);
    text_put(a + 5 + text_words(ng), text, nt);
    draw_noted(true);
    return 0;
}

// ---- setClipRect(x, y, w, h): kept for getClipRect(), and in the drawing state
typedef struct { int32_t at[4]; } Clip;
static void (*clip_original)(uint8_t *res, const Clip *clip);
static void run_clip(const uint32_t *a) {
    uint8_t *const gfx = (uint8_t *) (uintptr_t) a[0];
    memcpy(AT(AT(gfx, 0, uint8_t *), 96, uint8_t *(*)(uint8_t *))(gfx), a + 1, sizeof(Clip));
}
static void clip(uint8_t *res, const Clip *to) {
    if (!take()) { clip_original(res, to); return; }
    AT(res, 16, Clip) = *to;
    uint32_t *const a = draw_note(run_clip, 5);
    a[0] = AT(res, 12, uint32_t);
    memcpy(a + 1, to, sizeof(*to));
    draw_noted(false);
}

// ---- drawRect(r, g, b, a, x, y, x, y, bool), drawTexturedLine2D(sprite, 9 numbers)
#define NINE uint32_t b1, uint32_t b2, uint32_t b3, uint32_t b4, uint32_t b5, uint32_t b6, uint32_t b7, uint32_t b8, uint32_t b9
#define NINE_OF(a) a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8]
static void (*rect_original)(uint8_t *scene, NINE);
static void (*line_original)(uint8_t *scene, const char **sprite, NINE);
static void run_rect(const uint32_t *a) { rect_original((uint8_t *) (uintptr_t) a[9], NINE_OF(a)); }
static void run_line(const uint32_t *a) {
    const char *sprite = ((const Text *) (a + 10))->text;
    line_original((uint8_t *) (uintptr_t) a[9], &sprite, NINE_OF(a));
}
static void nine(uint32_t *a, uint8_t *scene, NINE) {
    a[0] = b1; a[1] = b2; a[2] = b3; a[3] = b4; a[4] = b5; a[5] = b6; a[6] = b7; a[7] = b8; a[8] = b9;
    a[9] = (uint32_t) (uintptr_t) scene;
}
static void rect(uint8_t *scene, NINE) {
    if (!take()) { rect_original(scene, b1, b2, b3, b4, b5, b6, b7, b8, b9); return; }
    nine(draw_note(run_rect, 10), scene, b1, b2, b3, b4, b5, b6, b7, b8, b9);
    draw_noted(false);
}
static void line(uint8_t *scene, const char **sprite, NINE) {
    const uint32_t n = length_of(*sprite);
    if (!take() || n > 256) { if (take()) draw_sync(); line_original(scene, sprite, b1, b2, b3, b4, b5, b6, b7, b8, b9); return; }
    uint32_t *const a = draw_note(run_line, 10 + text_words(n));
    nine(a, scene, b1, b2, b3, b4, b5, b6, b7, b8, b9);
    text_put(a + 10, *sprite, n);
    draw_noted(true);
}

// ---- Drawing the gravity fields: tables of the scripts all through, so it stays with them.
// It gets a drawing state of its own; its sprites are noted with that (sprites.c).
static int (*gravity_original)(uint8_t *scene, uint8_t *state);
static int gravity(uint8_t *scene, uint8_t *state) {
    static uint8_t own[160] __attribute__((aligned(8)));
    if (!take()) return gravity_original(scene, state);
    draw_capture = own;
    const int r = gravity_original(scene, state);
    draw_capture = NULL;
    return r;
}
__attribute__((naked)) static void at_gravity(void) {       // r0: gfx, r3: its functions; wants the state
    __asm__("ldr    ip, =draw_capture\n"
        "ldr    ip, [ip]\n"
        "cmp    ip, #0\n"
        "movne  r0, ip\n"
        "ldreq  r3, [r3, #96]\n"
        "blxeq  r3\n"
        "ldr    ip, =draw_to\n"
        "ldr    pc, [ip, #12]\n"
        ".ltorg\n");
}

// ---- The scripts call into the engine
// What is noted, or only reads what drawing leaves alone: getSpritePivot, getSpriteBounds, isPhysicsEnabled,
// getAngle, getClipRect
static const uint32_t together[] = {
    0x86200, 0x8585c, 0x716a4, 0x5a9f8, 0x5aa38, 0x5aadc, 0x59ae8, 0x5a758, 0x596a0, 0x59708, 0x59ac8, 0x2a2200, 0x2a3748, 0x5b9d0,
    0x611d0, 0x781fc, 0x5e3fc, 0x2a4038, 0x2a2fe8, 0x2a2ee8, 0x599d0,
    0x6ee8c, 0x2a2208, 0x2a2290,
};
// What scripts may call while the end of the drawing is still going on (they answer to
// contacts then): only about bodies.  getAngle() is of an object, and drawing leaves it alone.
static const uint32_t late_too[] = { 0x2a50e4, 0x6ee8c };
static uint32_t marks[32];
#define MARK(a) ((a) * 0x9e3779b1u >> 22)
enum { LUA_FROM = 0x3eb000, LUA_TO = 0x3fb000 };            // Lua's own library

void draw_before_call(uint32_t f) {
    if (f >= LUA_FROM && f < LUA_TO) return;
    if (f == draw_harmless) return;                         // the port's own, see overlay.c
    if (draw_open) {
        const uint32_t m = MARK(f);
        if (marks[m >> 5] >> (m & 31) & 1)
            for (unsigned i = 0; i < sizeof(together) / 4; i++) if (together[i] == f) return;
    } else for (unsigned i = 0; i < sizeof(late_too) / 4; i++) if (late_too[i] == f) return;
#ifdef ABSPACE_TOUR
    extern void step_joined(uint32_t function);
    if (draw_busy()) step_joined(f);
#endif
    draw_sync();
}

// ---- Around the scripts' drawing
void draw_begin(void) { draw_sync(); if (running) draw_open = true; }
__attribute__((naked)) static void at_draw(void) {          // in place of the call; goes on to it
    __asm__("push   {r0, lr}\n"
        "bl     draw_begin\n"
        "pop    {r0, lr}\n"
        "ldr    ip, =draw_to\n"
        "ldr    pc, [ip, #16]\n"
        ".ltorg\n");
}
// ---- After it: the next frame begins while this one is being drawn
unsigned draw_slack = 1000000;
static uint32_t base;
static uint32_t end_to[8] __attribute__((used));
static void (*release)(void *object), (*layers_original)(uint8_t *scene, uint32_t dt);

static void run_ended(const uint32_t *a) {                  // as the engine does after the scripts' drawing
    typedef void (*Method)(void *);
    void *const frame = (void *) (uintptr_t) a[0], *const gfx = (void *) (uintptr_t) a[1];
    AT(AT(frame, 0, uint8_t *), 228, Method)(frame);
    AT(AT(gfx, 0, uint8_t *), 236, Method)(gfx);
    memset((uint8_t *) gfx + 8, 0, 44);                     // its counters
}

#ifdef ABSPACE_CHECKS
// Test builds wait after all, every other time, and look at what the drawing reads: nothing
// of it may be different when this thread says that it waits.
bool draw_watching;
enum { SCENE = 1312, OBJECT = 284, GFX = 1024, OBJECTS = 400 };
static uint8_t was_scene[SCENE], was_gfx[GFX], was_object[OBJECTS][OBJECT];
static uint8_t *object_at[OBJECTS];
static int objects;
static uint32_t told[3][44];
static uint8_t *(*next_node)(uint8_t *node);
static void compare(int what, const char *name, const uint8_t *now, const uint8_t *was, unsigned size) {
    for (unsigned i = 0; i < size; i += 4) if (AT(now, i, uint32_t) != AT(was, i, uint32_t) && !(told[what][i / 128] >> (i / 4 & 31) & 1)) {
        told[what][i / 128] |= 1u << (i / 4 & 31);
        l_warn("LATE: %s +%u changes: %08x -> %08x", name, i, (unsigned) AT(was, i, uint32_t), (unsigned) AT(now, i, uint32_t));
    }
}
static void watch(uint8_t *gfx) {
    if (!drawn_scene) return;
    memcpy(was_scene, drawn_scene, SCENE);
    memcpy(was_gfx, watched_gfx = gfx, GFX);
    objects = 0;
    for (uint8_t *n = AT(drawn_scene, 468, uint8_t *); n != drawn_scene + 460 && objects < OBJECTS; n = next_node(n)) {
        object_at[objects] = AT(n, 20, uint8_t *);
        memcpy(was_object[objects], object_at[objects], OBJECT);
        objects++;
    }
    draw_watching = true;
}
static void watched(void) {
    static unsigned times, us;
    static unsigned long long all;
    draw_watching = false;
    compare(0, "scene", drawn_scene, was_scene, SCENE);
    compare(1, "gfx", watched_gfx, was_gfx, GFX);
    int k = 0;
    for (uint8_t *n = AT(drawn_scene, 468, uint8_t *); n != drawn_scene + 460 && k < objects; n = next_node(n), k++) {
        if (object_at[k] != AT(n, 20, uint8_t *)) { l_warn("LATE: objects differ"); break; }
        compare(2, "object", object_at[k], was_object[k], OBJECT);
    }
    all += objects;
    if (!(++times % 200)) l_info("LATE: %u times watched, %u objects each", times, (unsigned) (all / times));
    (void) us;
}
#endif

static bool late_on;
uint32_t draw_ended(void **frame, uint8_t *gfx) {
    if (!draw_open) return 0;
    // Without need the frame waits here, for the display too, and input is as fresh as can be.
    // Each change costs a frame or two, so a level that needs this keeps it.
    const bool on = draw_slack < (late_on ? 10000 : 1500);
#ifdef ABSPACE_TOUR
    if (on != late_on) { extern int sceClibPrintf(const char *, ...); sceClibPrintf("OVERLAP %d: slack %u\n", on, draw_slack); }
#endif
    late_on = on;
#ifdef ABSPACE_CHECKS
    static unsigned turn;
    const bool late = ++turn & 1;
#else
    const bool late = late_on;
#endif
    if (!late) {
        draw_sync();
        draw_open = false;
        return 0;
    }
    uint32_t *const a = draw_note(run_ended, 2);
    a[0] = (uint32_t) (uintptr_t) *frame;
    a[1] = (uint32_t) (uintptr_t) gfx;
    draw_open = false;
    draw_noted(true);
    release(*frame);                                        // the application has it, too
#ifdef ABSPACE_CHECKS
    if (turn & 2) { draw_sync(); watch(gfx); }
#endif
    return 1;
}
__attribute__((naked)) static void at_drawn(void) {         // r0: what holds the frame; at sp + 16: gfx
    __asm__("push   {r0, lr}\n"
        "ldr    r1, [sp, #24]\n"
        "bl     draw_ended\n"
        "cmp    r0, #0\n"
        "pop    {r0, lr}\n"
        "ldr    ip, =end_to\n"
        "ldreq  pc, [ip]\n"
        "ldr    pc, [ip, #4]\n"
        ".ltorg\n");
}

static void (*swap_now)(void);
static void run_swap(const uint32_t *a) { (void) a; swap_now(); }
bool draw_swap(void (*swap)(void)) {
    draw_end();
    if (!draw_busy()) return false;
    swap_now = swap;
    draw_note(run_swap, 0);
    draw_noted(true);
    return true;
}

// The background's layers move with the time: in turn, behind the last drawing
static void run_layers(const uint32_t *a) { layers_original((uint8_t *) (uintptr_t) a[0], a[1]); }
static void layers(uint8_t *scene, uint32_t dt) {
    if (!draw_busy()) { layers_original(scene, dt); return; }
    uint32_t *const a = draw_note(run_layers, 2);
    a[0] = (uint32_t) (uintptr_t) scene;
    a[1] = dt;
    draw_noted(true);
}

// Where this thread has to wait at last, whatever happened before
#ifdef ABSPACE_TOUR
#define JOINED(what) do { extern void step_joined(uint32_t function); if (draw_busy()) step_joined(what); } while (0)
#else
#define JOINED(what) (void) 0
#endif
void draw_sync_event(const uint8_t *event, uint32_t to) {
    (void) event; (void) to;
#ifdef ABSPACE_CHECKS
    static uint32_t seen[32];                               // which ones, and what they are given
    for (int i = 0; i < 32; i++) {
        if (seen[i] == to) break;
        if (seen[i]) continue;
        seen[i] = to;
        l_info("EVENT to %x: %x %x %x %x", (unsigned) (to - base), (unsigned) (AT(event, 0, const uint32_t) - base), (unsigned) (AT(event, 4, const uint32_t) - base),
               (unsigned) (AT(event, 8, const uint32_t) - base), (unsigned) (AT(event, 12, const uint32_t) - base));
        break;
    }
#endif
    if (to - base == 0x97070) return;       // every frame: hands out what else is due, by way of here
    JOINED(to - base);
    draw_sync();
}
__attribute__((naked)) static void at_places(void) {        // r4: the scene, whose objects are placed next
    __asm__("push   {r0, r1, r2, r3, ip, lr}\n"
        "bl     draw_sync\n"
        "pop    {r0, r1, r2, r3, ip, lr}\n"
        "ldr    r7, [r4, #468]\n"
        "vldr   s16, [r4, #744]\n"
        "ldr    ip, =end_to\n"
        "ldr    pc, [ip, #8]\n"
        ".ltorg\n");
}
__attribute__((naked)) static void at_paused(void) {        // the update's other ways
    __asm__("push   {r0, r1, r2, r3, ip, lr}\n"
        "bl     draw_sync\n"
        "pop    {r0, r1, r2, r3, ip, lr}\n"
        "ldr    r0, [r4, #140]\n"
        "add    r8, sp, #544\n"
        "ldr    ip, =end_to\n"
        "ldr    pc, [ip, #16]\n"
        ".ltorg\n");
}
__attribute__((naked)) static void at_no_physics(void) {
    __asm__("push   {r0, r1, r2, r3, ip, lr}\n"
        "bl     draw_sync\n"
        "pop    {r0, r1, r2, r3, ip, lr}\n"
        "ldr    ip, =end_to\n"
        "ldr    pc, [ip, #12]\n"
        ".ltorg\n");
}

// The picture's own clock is set for the next frame
typedef void (*SetClock)(uint8_t *gfx, uint32_t time);
static void run_clock(const uint32_t *a) { ((SetClock) (uintptr_t) a[0])((uint8_t *) (uintptr_t) a[1], a[2]); }
void draw_clock(uint8_t *gfx, uint32_t time, SetClock set) {
    if (!draw_busy()) { set(gfx, time); return; }
    uint32_t *const a = draw_note(run_clock, 3);
    a[0] = (uint32_t) (uintptr_t) set;
    a[1] = (uint32_t) (uintptr_t) gfx;
    a[2] = time;
    draw_noted(false);
}
__attribute__((naked)) static void at_clock(void) {         // in place of blx r6
    __asm__("mov    r2, r6\n"
        "b      draw_clock\n");
}

__attribute__((naked)) static void at_event_r3(void) {      // in place of blx r3 and blx ip
    __asm__("push   {r0, r1, r2, r3, ip, lr}\n"
        "mov    r1, r3\n"
        "bl     draw_sync_event\n"
        "pop    {r0, r1, r2, r3, ip, lr}\n"
        "bx     r3\n");
}
__attribute__((naked)) static void at_event_ip(void) {
    __asm__("push   {r0, r1, r2, r3, ip, lr}\n"
        "mov    r1, ip\n"
        "bl     draw_sync_event\n"
        "pop    {r0, r1, r2, r3, ip, lr}\n"
        "bx     ip\n");
}

#ifdef ABSPACE_CHECKS
// The drawing thread must not come near Lua.
uint32_t draw_lua_to[2];
void draw_near_lua(void) {
    static unsigned told;
    if (draw_on_thread() && told++ < 10) l_error("draw: the drawing thread uses Lua (%p)", __builtin_return_address(0));
}
#define LUA_CHECK(name, slot) __attribute__((naked)) static void name(void) { \
    __asm__("push {r0-r3, ip, lr}\n bl draw_near_lua\n pop {r0-r3, ip, lr}\n ldr ip, =draw_lua_to\n ldr pc, [ip, #" #slot "]\n .ltorg\n"); }
LUA_CHECK(at_lua0, 0) LUA_CHECK(at_lua1, 4)
#endif

static void *hook(so_module *mod, uint32_t at, const uint32_t code[2], const void *to) {
    uint32_t *const old = (uint32_t *) so_alloc_code(mod, 16);
    if (!old) return NULL;
    const uint32_t go_on[4] = { code[0], code[1], 0xe51ff004u, base + at + 8 };
    so_write(old, go_on, sizeof(go_on));
    const uint32_t jump[2] = { 0xe51ff004u, (uint32_t) (uintptr_t) to };
    so_write((void *) (base + at), jump, sizeof(jump));
    return old;
}

static void call(so_module *mod, uint32_t at, const void *to) {     // bl, by way of a jump close by
    uint32_t *const near = (uint32_t *) so_alloc_code(mod, 8);
    const uint32_t jump[2] = { 0xe51ff004u, (uint32_t) (uintptr_t) to };
    so_write(near, jump, sizeof(jump));
    const uint32_t bl = 0xeb000000u | (((uint32_t) (uintptr_t) near - (base + at) - 8) >> 2 & 0xffffffu);
    so_write((void *) (base + at), &bl, 4);
}

void draw_install(so_module *mod) {
    base = (uint32_t) mod->text_base;
    draw_harmless -= base;
    static const struct { uint32_t at, code[2]; } others[] = {
        { 0x2a3748, { 0xe92d4ff0, 0xe1a0a000 } }, { 0x5b9d0, { 0xe92d41f0, 0xed2d8b08 } }, { 0x611d0, { 0xe92d4070, 0xe24dd050 } },
        { 0x781fc, { 0xe92d4ff0, 0xed2d8b0c } }, { 0x288bc0, { 0xe92d4038, 0xe280c010 } },
    };
    // Places in the middle of a function: only looked at
    static const struct { uint32_t at, code[2]; } inside[] = {
        { 0x2a2200, { 0xe2800018, 0 } }, { 0x86260, { 0, 0xe1a01000 } }, { 0x859c8, { 0xe594008c, 0 } }, { 0x7825c, { 0xe5933060, 0xe12fff33 } },
        { 0x9c500, { 0xe1a00005, 0 } }, { 0x9c508, { 0xe59d0010, 0xe5903000 } }, { 0x9c524, { 0xe59d3014, 0xe3530001 } },
        { 0x952ec, { 0xe59471d4, 0xed948aba } }, { 0x96278, { 0xe5941010, 0 } }, { 0x9651c, { 0xe594008c, 0xe28d8e22 } }, { 0xd5f30, { 0xee171a90, 0xe12fff36 } }, { 0x3ac178, { 0xe590300c, 0xe12fff33 } },
        { 0xd6234, { 0, 0xe12fff3c } }, { 0x94e20, { 0, 0xebff3143 } }, { 0x61338, { 0xe92d4ff0, 0xed2d8b04 } }, { 0x96284, { 0xe5940084, 0xeb07ca46 } }, { 0x286ef0, { 0xe92d4ff8, 0 } }, { 0x2872e0, { 0xe92d4ff0, 0xed2d8b02 } }, { 0x5f318, { 0xe92d43f0, 0xe24dd0ec } },
        { 0x71818, { 0xebfff539, 0xe59f1230 } }, { 0x71854, { 0xe5d530f4, 0 } }, { 0x717f4, { 0, 0xe28bb001 } },
        { 0x865cc, { 0xeb080704, 0 } }, { 0x865e0, { 0xeb080732, 0 } }, { 0x866b0, { 0xeb080270, 0 } }, { 0x86890, { 0xeb0801f8, 0 } }, { 0x866dc, { 0xe1a0800a, 0xe1a0900a } },
        { 0x866e4, { 0xee2cea2b, 0xea000073 } }, { 0x86974, { 0xe3a0a001, 0 } },
    };
    for (int i = 0; i < SIMPLE; i++) if (memcmp((void *) (base + simple[i].at), simple[i].code, 8)) {
        l_warn("draw: unknown code at %x (%08x %08x); drawing stays on the main thread", (unsigned) simple[i].at,
               (unsigned) *(uint32_t *) (base + simple[i].at), (unsigned) *(uint32_t *) (base + simple[i].at + 4));
        return;
    }
    for (unsigned i = 0; i < sizeof(others) / sizeof(*others); i++) if (memcmp((void *) (base + others[i].at), others[i].code, 8)) {
        l_warn("draw: unknown code at %x (%08x %08x)", (unsigned) others[i].at, (unsigned) *(uint32_t *) (base + others[i].at), (unsigned) *(uint32_t *) (base + others[i].at + 4));
        return;
    }
    for (unsigned i = 0; i < sizeof(inside) / sizeof(*inside); i++) for (int k = 0; k < 2; k++)
        if (inside[i].code[k] && *(uint32_t *) (base + inside[i].at + k * 4) != inside[i].code[k]) {
            l_warn("draw: unknown code at %x (%08x)", (unsigned) inside[i].at + k * 4, (unsigned) *(uint32_t *) (base + inside[i].at + k * 4));
            return;
        }

    more = sceKernelCreateSema("draw more", 0, 0, 1, NULL);
    idle = sceKernelCreateSema("draw idle", 0, 0, 1, NULL);
    __asm__ volatile("vmrs %0, fpscr" : "=r"(mode));
    screen_table = (void *) (base + 0x5f318);
    field_x = (Field) (base + 0x5dc98);
    field_y = (Field) (base + 0x5dc04);
    table_done = (void *) (base + 0x2fff1c);
    device_model = (void *) (base + 0x5e5b4);
    font_original = (void *) (base + 0x286ef0);
    string_draw = (void *) (base + 0x2872e0);
    alignment = (void *) (base + 0x282b38);
    draw_to[0] = base + 0x54f168 + 1;                       // std::string(const char *), Thumb code
    draw_to[1] = base + 0x862c0;
    draw_to[2] = base + 0x85a54;
    draw_to[3] = base + 0x78264;
    draw_to[4] = base + 0x75a9c;
    end_to[0] = base + 0x2f2c58;
    end_to[1] = base + 0x9c524;
    end_to[2] = base + 0x952f4;
    end_to[3] = base + 0x288ba8;
    end_to[4] = base + 0x96524;
    release = (void *) (base + 0x3b132c);
    layers_original = (void *) (base + 0x61338);
#ifdef ABSPACE_CHECKS
    next_node = (void *) (base + 0x521864 + 1);          // Thumb code
#endif
    for (unsigned i = 0; i < sizeof(together) / 4; i++) marks[MARK(together[i]) >> 5] |= 1u << (MARK(together[i]) & 31);

    for (int i = 0; i < SIMPLE; i++) simple_original[i] = hook(mod, simple[i].at, simple[i].code, simple_to[i]);
    string_original = hook(mod, others[0].at, others[0].code, string);
    rect_original = hook(mod, others[1].at, others[1].code, rect);
    line_original = hook(mod, others[2].at, others[2].code, line);
    gravity_original = hook(mod, others[3].at, others[3].code, gravity);
    clip_original = hook(mod, others[4].at, others[4].code, clip);
    const struct { uint32_t at; const void *to; } jumps[] = { { 0x2a2200, font }, { 0x86260, at_background }, { 0x859c8, at_foreground }, { 0x7825c, at_gravity }, { 0x952ec, at_places }, { 0x9651c, at_paused } };
    for (unsigned i = 0; i < sizeof(jumps) / sizeof(*jumps); i++) {
        const uint32_t jump[2] = { 0xe51ff004u, (uint32_t) (uintptr_t) jumps[i].to };
        so_write((void *) (base + jumps[i].at), jump, sizeof(jump));
    }
    object_original = (void *) (base + 0x6ed04);
    object_to[0] = base + 0x71854;
    object_to[1] = base + 0x717f4;
    call(mod, 0x71818, at_object);
    if (sprites_native) {
        call(mod, 0x865cc, placed_pivot_x);
        call(mod, 0x865e0, placed_pivot_y);
        call(mod, 0x866b0, placed_draw);
        call(mod, 0x86890, placed_draw);
        pieces_to[0] = base + 0x86974;
        pieces_to[1] = base + 0x866e4;
        const uint32_t jump[2] = { 0xe51ff004u, (uint32_t) (uintptr_t) at_pieces };
        so_write((void *) (base + 0x866dc), jump, sizeof(jump));
    }
    call(mod, 0x9c4fc, at_draw);
    call(mod, 0x9c504, at_drawn);
    call(mod, 0x94e24, layers);
    call(mod, 0x96288, at_no_physics);
    call(mod, 0xd5f34, at_clock);
    call(mod, 0x3ac17c, at_event_r3);
    call(mod, 0xd6238, at_event_ip);
#ifdef ABSPACE_CHECKS
    static const uint32_t lua[2] = { 0x302594, 0x303180 };
    const void *const lua_to[2] = { at_lua0, at_lua1 };
    for (int i = 0; i < 2; i++) {
        const uint32_t code[2] = { *(uint32_t *) (base + lua[i]), *(uint32_t *) (base + lua[i] + 4) };
        l_info("draw: watching Lua at %x: %08x %08x", (unsigned) lua[i], (unsigned) code[0], (unsigned) code[1]);
        draw_lua_to[i] = (uint32_t) (uintptr_t) hook(mod, lua[i], code, lua_to[i]);
    }
#endif
    pthread_attr_t attr;
    pthread_t thread;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, STACK);
    running = more >= 0 && idle >= 0 && !pthread_create(&thread, &attr, drawer, NULL);
    pthread_attr_destroy(&attr);
    if (running) l_success("draw: on a thread of its own");
    else l_error("draw: no thread");
}
