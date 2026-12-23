// The heaviest part of the physics on another core.
//
// The engine moves its world 30 times a second and shows 60 pictures: every other frame
// carries a whole step, and the picture of that frame still shows the state before it (the
// new one is blended in from the next frame on).  So the step is split here:
//
//   this frame   forces, finding contacts and all their callbacks, as ever; then
//                b2World::Solve(), which is pure arithmetic and calls nothing back, starts on
//                core 1 while this thread goes on with the scripts and the drawing
//   next frame   the rest of the step (fast things, the scripts' part after a step), first
//
// The arithmetic and its order stay the engine's own.  Whatever reads or changes a body in
// between waits for the solver first: scripts reach the engine through one call in the Lua
// interpreter, which is where that is looked after (needs_world).
#include "draw.h"
#include "physics.h"
#include "utils/logger.h"
#include "utils/stats.h"

#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <stdbool.h>
#include <string.h>

typedef struct { float dt, inv_dt, ratio; int32_t velocity_rounds, position_rounds; uint8_t warm; } TimeStep;
enum { FLAGS = 102868, MANAGER = 102872, INV_DT0 = 102988, WARM = 102992, CONTINUOUS = 102993, COMPLETE = 102995 };
enum { NEW_FIXTURE = 1, LOCKED = 2, CLEAR_FORCES = 4 };
enum { SCENE_WORLD = 452, SCENE_TIME = 744, SCENE_SPEED = 788 };
#define AT_(p, o, T) (*(T *) ((p) + (o)))
static const float TICK = 1.f / 60.f, STEP = 1.f / 30.f;

static void (*find_contacts)(uint8_t *manager), (*engine_collide)(uint8_t *manager);
static void (*engine_solve)(uint8_t *world, const TimeStep *), (*engine_solve_fast)(uint8_t *world, const TimeStep *);
static void (*clear_forces)(uint8_t *world), (*engine_place)(uint8_t *body, const float *at, uint32_t angle);

// NONE; COLLIDED: contacts are done; RUNNING: the solver is at work; SOLVED: only the fast things are left
static enum { NONE, COLLIDED, RUNNING, SOLVED } state;
static uint8_t *world;
static TimeStep step;
static uint32_t mode;                           // how the game's thread rounds
static SceUID go = -1, done = -1;
uint32_t step_rest;                             // the engine's own part after a step is still to come
float step_held;                                // this frame's time, held back until that is done
uint32_t step_to[8];                            // addresses in the engine for the stubs below

// Things a script put somewhere while the solver ran.
static struct { uint8_t *body; float at[2]; } moved[64];
static int moves;
// Joints whose limits a script asked to look after meanwhile: gamelua.checkJointLimits(name)
enum { CHECK_LIMITS = 0x5ebb0 };
typedef struct { uint32_t length, room; int32_t owners; char text[52]; } Name;      // std::string's
static Name limits[16];
static int limit_count;
static uint8_t *limits_scene;
static void (*check_limits)(uint8_t *scene, const char **name);

static int solver(SceSize size, void *arg) {
    (void) size; (void) arg;
    for (;;) {
        if (sceKernelWaitSema(go, 1, NULL) < 0) return 0;
        __asm__ volatile("vmsr fpscr, %0" :: "r"(mode));
        engine_solve(world, &step);
        sceKernelSignalSema(done, 1);
    }
}

// Whether putting the body there would change nothing; see is_there() in lua_fast.c.
static bool is_at(const uint8_t *b, const float *at) {
    const uint32_t *const body = (const uint32_t *) b, *const to = (const uint32_t *) at;
    return body[3] == to[0] && body[4] == to[1] && !(body[7] << 1) && !(body[8] << 1) && body[9] == to[0] && body[10] == to[1] &&
           body[11] == to[0] && body[12] == to[1] && body[13] == body[14];
}

// The world is as after b2World::Solve() and may be read and changed.
static void solved(void) {
    if (state == COLLIDED) engine_solve(world, &step);
    else if (state == RUNNING) {
#ifdef ABSPACE_TOUR
        extern unsigned solve_wait_us;
        const unsigned t = sceKernelGetProcessTimeLow();
        sceKernelWaitSema(done, 1, NULL);
        solve_wait_us += sceKernelGetProcessTimeLow() - t;
#else
        sceKernelWaitSema(done, 1, NULL);
#endif
    }
    else return;
    state = SOLVED;
    AT_(world, FLAGS, uint32_t) &= ~LOCKED;
    for (int i = 0; i < moves; i++)
        if (!is_at(moved[i].body, moved[i].at)) engine_place(moved[i].body, moved[i].at, AT_(moved[i].body, 56, uint32_t));
    moves = 0;
    for (int i = 0; i < limit_count; i++) {
        const char *name = limits[i].text;
        check_limits(limits_scene, &name);
    }
    limit_count = 0;
}

static bool check_later(uint8_t *scene, const char *name, uint32_t length) {
    if (limit_count == 16 || length >= sizeof(limits[0].text)) return false;
    Name *const n = &limits[limit_count++];
    n->length = n->room = length;
    n->owners = 0;
    memcpy(n->text, name, length + 1);
    limits_scene = scene;
    return true;
}

static void finish(void) {
    if (state == NONE) return;
    solved();
    AT_(world, FLAGS, uint32_t) |= LOCKED;
    if (AT_(world, CONTINUOUS, uint8_t)) engine_solve_fast(world, &step);
    AT_(world, INV_DT0, float) = step.inv_dt;
    if (AT_(world, FLAGS, uint32_t) & CLEAR_FORCES) clear_forces(world);
    AT_(world, FLAGS, uint32_t) &= ~LOCKED;
    state = NONE;
}

// b2World::Step(); returns 1 if the rest comes with the next frame.
int step_world(uint8_t *w, float dt, int rounds, uint8_t *scene) {
    finish();
    world = w;
    if (AT_(w, FLAGS, uint32_t) & NEW_FIXTURE) {
        find_contacts(w + MANAGER);
        AT_(w, FLAGS, uint32_t) &= ~NEW_FIXTURE;
    }
    AT_(w, FLAGS, uint32_t) |= LOCKED;
    step.dt = dt;
    step.inv_dt = 1.f / dt;
    step.ratio = AT_(w, INV_DT0, float) * dt;
    step.velocity_rounds = step.position_rounds = rounds;
    step.warm = AT_(w, WARM, uint8_t);
    engine_collide(w + MANAGER);
    state = COLLIDED;
    // The picture of this frame then carries on from the last two states, by `over`; in the
    // usual case, a step every second frame, that is nothing at all.
    float over = AT_(scene, SCENE_TIME, float) - STEP;
    if (AT_(scene, SCENE_SPEED, float) == 1.f && over < STEP) {
        const float whole = (float) (int) (over * 60.f + 0.5f) * TICK;      // time in whole sixtieths, see step_frame()
        AT_(scene, SCENE_TIME, float) = STEP + (over = whole);
    }
    if (go >= 0 && AT_(w, COMPLETE, uint8_t) && over < STEP * 0.99f) {
        STAT(step_split, 1);
        step_rest = 1;
        return 1;
    }
    STAT(step_whole, 1);
    if (!AT_(w, COMPLETE, uint8_t)) state = SOLVED;
    finish();
    return 0;
}

// Everything the engine reads from bodies in this frame has been read.
void step_start(void) {
    draw_sync();
    if (state != COLLIDED) return;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(mode));
    state = RUNNING;
    sceKernelSignalSema(go, 1);
}

// The frame begins.  Time comes in whole sixtieths of a second as the screen does: measured
// time jitters around them, which made things jitter too.  What is left over is kept.
#ifdef ABSPACE_CALLS
extern int step_updating;
#endif
float step_frame(float dt) {
    static float owed;
#ifdef ABSPACE_CALLS
    step_updating = 1;
#endif
    draw_end();                     // was done unless a script's drawing broke off
    finish();
    if (!(dt > 0.f) || dt > 0.09f) return dt;
    const float ticks = dt * 60.f + owed;
    const int n = ticks < 1.85f ? 1 : (int) (ticks + 0.5f);
    owed = (ticks - (float) n) * 0.98f;
    owed = owed < -1.f ? -1.f : owed > 1.f ? 1.f : owed;
    return (float) n * TICK;
}

// b2World is about to be replaced.
void step_new_world(uint8_t *scene) {
    limit_count = 0;
    if (state != NONE) solved();
    state = NONE;
    if (step_rest) AT_(scene, SCENE_TIME, float) = 0.f;
    step_rest = 0;
    step_held = 0.f;
}

void step_place(uint8_t *body, const float *at, uint32_t angle) {
    if (state == RUNNING && moves < 64) {
        moved[moves].body = body;
        moved[moves].at[0] = at[0];
        moved[moves++].at[1] = at[1];
        return;
    }
    solved();
    engine_place(body, at, angle);
}

bool step_busy(void) { return state == RUNNING; }

void step_remove(void) { solved(); }

// ---- The scripts' way into the engine
// Member functions that read or change a body, a joint or the world (_analysis/reach.py).
// Not among them: getVelocity() and getAngularVelocity(), one number each, which the scripts
// compare with a threshold (a pig's mood, a splash): the value from before the step will do.
static const uint32_t needs_world[] = {
    0x6b7a0, 0x81c6c, 0x825ec, 0x836b4, 0x82e04, 0x70e98, 0x81348, 0x7ae84, 0x6b99c, 0x7a1ac, 0x7a428, 0x6c2b8, 0x6c340,
    0x6c40c, 0x6c528, 0x6c60c, 0x6c6d8, 0x6c7a4, 0x6c378, 0x7cee0, 0x7cb08, 0x5eb10, 0x84920, 0x6c23c,
    0x6c208, 0x6f318, 0x824dc, 0x6c88c, 0x6eea4, 0x73974, 0x6ea98, 0x8ff20, 0x8ff74, 0x91000, 0x67a90, 0x7dce0,
    0x812d4, 0x8154c, 0x6f6dc, 0x6d9bc, 0x8ec84, 0x6b8b4, 0x6b7cc, 0x83f64,
};
static uint32_t base, marks[32];
#define MARK(a) ((a) * 0x9e3779b1u >> 22)

typedef struct { uint32_t v, tt; } Value;
typedef struct { uint8_t head[16]; int (*f)(void *L); Value up[3]; } Closure;   // up[1]: the member function
_Static_assert(offsetof(Closure, up) == 20, "layout");

static int nothing(void *L) { (void) L; return 0; }

// Before a script's call into the engine; returns the function to go on with.
void *step_before_call(void *L, Closure ***ci) {
    const Closure *const c = *ci[1];
#ifdef ABSPACE_CALLS
    extern void step_count_start(void *ci, uint32_t which);
    step_count_start(ci, c->head[7] >= 3 && c->up[1].tt == 2 && c->up[1].v ? c->up[1].v - base : (uint32_t) (uintptr_t) c->f - base);
#endif
    if (draw_busy()) draw_before_call(c->head[7] >= 3 && c->up[1].tt == 2 && c->up[1].v ? c->up[1].v - base : (uint32_t) (uintptr_t) c->f - base);
    if ((state == RUNNING || state == COLLIDED) && c->head[7] >= 3 && c->up[1].tt == 2) {
        const uint32_t a = c->up[1].v - base, m = MARK(a);
        if (a == CHECK_LIMITS) {
            const Value *const arg = AT_((uint8_t *) L, 12, const Value *);
            if (arg < AT_((uint8_t *) L, 8, const Value *) && arg->tt == 4 && c->up[2].v == 0 &&
                check_later((uint8_t *) (uintptr_t) c->up[0].v, (const char *) (uintptr_t) arg->v + 16, *(uint32_t *) (uintptr_t) (arg->v + 12))) return nothing;
            solved();
        }
        if (marks[m >> 5] >> (m & 31) & 1)
            for (unsigned i = 0; i < sizeof(needs_world) / 4; i++) if (needs_world[i] == a) {
                STAT(step_join, 1);
#ifdef ABSPACE_TOUR
                extern void step_joined(uint32_t function);
                step_joined(a);
#endif
                solved();
                break;
            }
    }
    return c->f;
}

// r0 is the lua_State, r3 its ci.  The engine throws exceptions through here, which cannot
// pass a frame of ours: the function is jumped to, not called.
__attribute__((naked)) static void step_call(void) {
    __asm__("push   {r0, lr}\n"
        "mov    r1, r3\n"
        "bl     step_before_call\n"
        "mov    ip, r0\n"
        "pop    {r0, lr}\n"
        "bx     ip\n");
}

#ifdef ABSPACE_CALLS
// How often and how long the scripts' calls into the engine take, updating and drawing.
#include <psp2/kernel/processmgr.h>
static struct { uint32_t which; unsigned n, us; } calls[2][256];
static struct { void *ci; uint32_t which; unsigned start; } open_calls[64];
static int depth;
int step_updating;
void step_count_start(void *ci, uint32_t which) {
    while (depth && open_calls[depth - 1].ci >= ci) depth--;        // left by an exception
    if (which == 0x86200) step_updating = 0;                        // drawBackgroundNative comes first
    if (depth == 64) return;
    open_calls[depth].ci = ci;
    open_calls[depth].which = which;
    open_calls[depth++].start = sceKernelGetProcessTimeLow();
}
void step_count_end(uint8_t *L) {
    void *const ci = AT_(L, 20, void *);
    while (depth && open_calls[depth - 1].ci > ci) depth--;
    if (!depth || open_calls[depth - 1].ci != ci) return;
    const uint32_t which = open_calls[--depth].which;
    const unsigned d = sceKernelGetProcessTimeLow() - open_calls[depth].start;
    for (unsigned i = which * 0x9e3779b1u >> 24, k = 0; k < 256; k++, i = (i + 1) & 255) {
        if (calls[step_updating][i].which && calls[step_updating][i].which != which) continue;
        calls[step_updating][i].which = which;
        calls[step_updating][i].n++;
        calls[step_updating][i].us += d;
        break;
    }
}
uint32_t step_called_to;
__attribute__((naked)) static void at_called(void) {        // in place of cmp r0, #0; movlt r0, #2; r4 is the lua_State
    __asm__("push   {r0, lr}\n"
        "mov    r0, r4\n"
        "bl     step_count_end\n"
        "pop    {r0, lr}\n"
        "ldr    ip, =step_called_to\n"
        "ldr    ip, [ip]\n"
        "cmp    r0, #0\n"
        "movlt  r0, #2\n"
        "bx     ip\n"
        ".ltorg\n");
}
void step_calls_report(unsigned frames) {
    extern int sceClibPrintf(const char *, ...);
    for (int u = 0; u < 2; u++)
        for (int k = 0; k < 24; k++) {
            int best = 0;
            for (int i = 1; i < 256; i++) if (calls[u][i].us > calls[u][best].us) best = i;
            if (!calls[u][best].us) break;
            sceClibPrintf("CALL %s %x n=%u us=%u\n", u ? "update" : "draw", (unsigned) calls[u][best].which, calls[u][best].n * 10 / frames, calls[u][best].us / frames);
            calls[u][best].us = 0;
        }
    memset(calls, 0, sizeof(calls));
}
#endif

#ifdef ABSPACE_TOUR
static struct { uint32_t a; unsigned n; } joined[24];
void step_joined(uint32_t a) {
    for (int i = 0; i < 24; i++) if (joined[i].a == a || !joined[i].a) { joined[i].a = a; joined[i].n++; return; }
}
void step_report(void) {
    extern int sceClibPrintf(const char *, ...);
    for (int i = 0; i < 24 && joined[i].a; i++) sceClibPrintf("JOIN %x %u\n", (unsigned) joined[i].a, joined[i].n);
    memset(joined, 0, sizeof(joined));
}
#endif

// ---- Stubs, reached by jumps written over the engine's code
// In GameLua's update r4 is the scene, s22 the frame's time, s18 a step's.
// Its first two instructions
__attribute__((naked)) static void at_frame(void) {
    __asm__("push   {r0, r2, r3, ip, lr}\n"
        "sub    sp, sp, #4\n"
        "mov    r0, r1\n"
        "bl     step_frame\n"
        "mov    r1, r0\n"
        "add    sp, sp, #4\n"
        "pop    {r0, r2, r3, ip, lr}\n"
        "push   {r4, r5, r6, r7, r8, r9, sl, fp, lr}\n"
        "vpush  {d8-d15}\n"
        "ldr    ip, =step_to\n"
        "ldr    pc, [ip, #0]\n"
        ".ltorg\n");
}

// Time is added up: with a rest to do, go there first, to where the step returned.
__attribute__((naked)) static void at_time(void) {
    __asm__("ldr    ip, =step_rest\n"
        "ldr    r0, [ip]\n"
        "cmp    r0, #0\n"
        "bne    1f\n"
        "vadd.f32 s15, s22, s15\n"
        "vstr   s15, [r4, #744]\n"
        "ldr    ip, =step_to\n"
        "ldr    pc, [ip, #4]\n"
        "1:\n"
        "mov    r0, #0\n"
        "str    r0, [ip]\n"
        "ldr    ip, =step_held\n"
        "vstr   s22, [ip]\n"
        "mov    r5, #0\n"
        "add    sl, r4, #460\n"
        "ldr    ip, =step_to\n"
        "ldr    pc, [ip, #8]\n"
        ".ltorg\n");
}

// After the places were copied: the time held back
__attribute__((naked)) static void at_copied(void) {
    __asm__("vldr   s15, [r4, #744]\n"
        "ldr    ip, =step_held\n"
        "vldr   s14, [ip]\n"
        "mov    r0, #0\n"
        "str    r0, [ip]\n"
        "vadd.f32 s15, s15, s14\n"
        "vstr   s15, [r4, #744]\n"
        "vcmpe.f32 s15, s18\n"
        "ldr    ip, =step_to\n"
        "ldr    pc, [ip, #12]\n"
        ".ltorg\n");
}

// The call of b2World::Step(world, dt, 10, 10)
__attribute__((naked)) static void at_step(void) {
    __asm__("push   {r4, lr}\n"
        "mov    r3, r4\n"
        "bl     step_world\n"
        "pop    {r4, lr}\n"
        "cmp    r0, #0\n"
        "bxeq   lr\n"
        "ldr    ip, =step_to\n"
        "ldr    pc, [ip, #16]\n"
        ".ltorg\n");
}

// The call that prepares the scripts' update
__attribute__((naked)) static void at_update(void) {
    __asm__("push   {r0, r1, r2, r3, ip, lr}\n"
        "bl     step_start\n"
        "pop    {r0, r1, r2, r3, ip, lr}\n"
        "ldr    ip, =step_to\n"
        "ldr    pc, [ip, #20]\n"
        ".ltorg\n");
}

// b2World::DestroyBody(), also called by the engine itself
__attribute__((naked)) static void at_remove(void) {
    __asm__("push   {r0, r1, r2, r3, ip, lr}\n"
        "bl     step_remove\n"
        "pop    {r0, r1, r2, r3, ip, lr}\n"
        "ldr    ip, =step_to\n"
        "ldr    pc, [ip, #24]\n"
        ".ltorg\n");
}

// A new world for the scene in r0
__attribute__((naked)) static void at_world(void) {
    __asm__("push   {r0, r1, r2, r3, ip, lr}\n"
        "bl     step_new_world\n"
        "pop    {r0, r1, r2, r3, ip, lr}\n"
        "ldr    ip, =step_to\n"
        "ldr    pc, [ip, #28]\n"
        ".ltorg\n");
}

void step_install(so_module *mod) {
    // Offsets in the supported .so; the code there is checked before use.
    enum { FRAME = 0x94ba4, TIME = 0x94e48, COPIED = 0x952a0, STEP_CALL = 0x94fac, UPDATE_CALL = 0x95c00, REST = 0x94fb4,
           AFTER = 0x952b8, REMOVE = 0x48ea00, WORLD = 0x6015c, PLACE_CALL = 0x79834, LUA_CALL = 0x3f724c };
    static const struct { uint32_t at, code[2]; } known[] = {
        { FRAME, { 0xe92d4ff0, 0xed2d8b10 } }, { TIME, { 0xee7b7a27, 0xedc47aba } }, { COPIED, { 0xedd47aba, 0xeef47ac9 } },
        { WORLD, { 0xe92d40f8, 0xe1a04000 } }, { REMOVE, { 0xe30921d4, 0xe3402001 } }, { LUA_CALL, { 0xe5933004, 0xe5933000 } }, { LUA_CALL + 8, { 0xe5933010, 0xe12fff33 } },
        { REST, { 0xedd47aba, 0xee777ac9 } },
    };
    static const struct { uint32_t at, code; } calls[] = { { STEP_CALL, 0xeb0feae0 }, { UPDATE_CALL, 0xebff3c5d }, { PLACE_CALL, 0xeb104d29 } };
    base = (uint32_t) mod->text_base;
    if (mod->text_size < 0x490000) return;
    for (unsigned i = 0; i < sizeof(known) / sizeof(*known); i++)
        if (memcmp((void *) (base + known[i].at), known[i].code, 8)) { l_warn("step: unknown code at %x; keeping it", (unsigned) known[i].at); return; }
    for (unsigned i = 0; i < 3; i++)
        if (*(uint32_t *) (base + calls[i].at) != calls[i].code) { l_warn("step: unknown call at %x; keeping it", (unsigned) calls[i].at); return; }
    uint32_t *const far = (uint32_t *) so_alloc_code(mod, 14 * 4);
    if (!far) return;
    go = sceKernelCreateSema("step go", 0, 0, 1, NULL);
    done = sceKernelCreateSema("step done", 0, 0, 1, NULL);
    SceUID thread = sceKernelCreateThread("step", solver, 64, 0x10000, 0, SCE_KERNEL_CPU_MASK_USER_1, NULL);
    if (go < 0 || done < 0 || thread < 0 || sceKernelStartThread(thread, 0, NULL) < 0) {
        l_warn("step: no solver thread");
        go = -1;
    }
    find_contacts = (void *) (base + 0x48dd30);
    engine_collide = (void *) (base + 0x48d6e4);
    engine_solve = (void *) (base + 0x48eb58);
    engine_solve_fast = (void *) (base + 0x48efa4);
    clear_forces = (void *) (base + 0x48fd24);
    check_limits = (void *) (base + CHECK_LIMITS);
    engine_place = (void *) (base + 0x48cce0);
    for (unsigned i = 0; i < sizeof(needs_world) / 4; i++) marks[MARK(needs_world[i]) >> 5] |= 1u << (MARK(needs_world[i]) & 31);

    // Three jumps near enough for the engine's calls, and the starts of two functions
    const uint32_t *const removal = (uint32_t *) (base + REMOVE), *const start = (uint32_t *) (base + WORLD);
    const uint32_t near[14] = { 0xe51ff004u, (uint32_t) (uintptr_t) at_step, 0xe51ff004u, (uint32_t) (uintptr_t) at_update,
                                0xe51ff004u, (uint32_t) (uintptr_t) step_place, start[0], start[1], 0xe51ff004u, base + WORLD + 8,
                                removal[0], removal[1], 0xe51ff004u, base + REMOVE + 8 };
    so_write(far, near, sizeof(near));
    step_to[0] = base + FRAME + 8;
    step_to[1] = base + TIME + 8;
    step_to[2] = base + REST;
    step_to[3] = base + COPIED + 8;
    step_to[4] = base + AFTER;
    step_to[5] = base + 0x64d7c;
    step_to[6] = (uint32_t) (uintptr_t) (far + 10);
    step_to[7] = (uint32_t) (uintptr_t) (far + 6);
    const struct { uint32_t at; void *to; } jumps[] = { { FRAME, at_frame }, { TIME, at_time }, { COPIED, at_copied }, { WORLD, at_world }, { REMOVE, at_remove } };
    for (unsigned i = 0; i < 5; i++) {
        const uint32_t jump[2] = { 0xe51ff004u, (uint32_t) (uintptr_t) jumps[i].to };
        so_write((void *) (base + jumps[i].at), jump, sizeof(jump));
    }
    for (unsigned i = 0; i < 3; i++) {
        const uint32_t at = base + calls[i].at, bl = 0xeb000000u | (((uint32_t) (uintptr_t) (far + 2 * i) - at - 8) >> 2 & 0xffffff);
        so_write((void *) at, &bl, 4);
    }
    const uint32_t to = (uint32_t) (uintptr_t) step_call;       // movw ip; movt ip; nop; blx ip
    const uint32_t call[4] = { 0xe300c000u | (to & 0xf000) << 4 | (to & 0xfff), 0xe340c000u | (to >> 28) << 16 | (to >> 16 & 0xfff), 0xe1a00000u, 0xe12fff3cu };
    so_write((void *) (base + LUA_CALL), call, sizeof(call));
#ifdef ABSPACE_CALLS
    step_called_to = base + LUA_CALL + 24;
    const uint32_t called[2] = { 0xe51ff004u, (uint32_t) (uintptr_t) at_called };
    so_write((void *) (base + LUA_CALL + 16), called, sizeof(called));
#endif
    l_success("step: solver on its own core");
}
