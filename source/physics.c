// Native version of the costliest loop of the game's physics (Box2D 2.2):
// b2ContactSolver::SolvePositionConstraints(), up to ten rounds over every contact.
// The original takes the sine and cosine of both bodies for every contact point of
// every round, although an angle only changes when the point had to be pushed.
// The arithmetic is the original's, operation by operation (so no -ffast-math here):
// the same shot must end the same way.
#include "physics.h"
#include "reimpl/fast_sincos.h"
#include "utils/logger.h"

#include <kubridge.h>
#include <psp2/kernel/threadmgr.h>
#include <stdbool.h>
#include <string.h>

typedef struct { float x, y; } Vec2;
typedef struct { Vec2 c; float a; } Position;
typedef struct {
    Vec2 points[2], normal, point;
    int32_t a, b;
    float mass_a, mass_b;
    Vec2 center_a, center_b;
    float inertia_a, inertia_b;
    int32_t type;                               // 0 circles, 1 face of A, 2 face of B
    float radius_a, radius_b;
    int32_t count;
} Constraint;
typedef struct {
    uint8_t other[24];
    Position *positions;
    uint8_t other2[8];
    Constraint *constraints;
    uint8_t other3[8];
    int32_t count;
} Solver;
_Static_assert(sizeof(Constraint) == 88 && offsetof(Solver, constraints) == 36 && offsetof(Solver, count) == 48, "layout");

// Sine and cosine of the bodies met last, by their place in the island.
typedef struct { uint32_t angle; float s, c; } Turn;    // angle: inverted bits
static Turn turns[128];

static inline __attribute__((always_inline)) const Turn *turn_of(int body, float angle) {
    uint32_t bits;
    memcpy(&bits, &angle, 4);
    Turn *t = &turns[body & 127];
    if (__builtin_expect(t->angle != ~bits, 0)) {
        t->angle = ~bits;
        fast_sincosf(angle, &t->s, &t->c);
    }
    return t;
}

static int solve_positions(Solver *solver) {
    float least = 0;
    Position *const positions = solver->positions;
    for (Constraint *k = solver->constraints, *end = k + solver->count; k < end; k++) {
        __builtin_prefetch(k + 1);
        __builtin_prefetch((uint8_t *) (k + 1) + 64);
        const int points = k->count;
        if (points <= 0) continue;
        Position *const at_a = &positions[k->a], *const at_b = &positions[k->b];
        Position a = *at_a, b = *at_b;
        for (int j = 0; j < points; j++) {
            const Turn *t = turn_of(k->a, a.a);
            const float sa = t->s, ca = t->c;
            t = turn_of(k->b, b.a);
            const float sb = t->s, cb = t->c;
            const Vec2 pa = { a.c.x - (ca * k->center_a.x - sa * k->center_a.y), a.c.y - (ca * k->center_a.y + sa * k->center_a.x) };
            const Vec2 pb = { b.c.x - (cb * k->center_b.x - sb * k->center_b.y), b.c.y - (cb * k->center_b.y + sb * k->center_b.x) };

            Vec2 n = { 0, 0 }, p = { 0, 0 };
            float separation = 0;
            if (k->type == 1) {
                n = (Vec2) { ca * k->normal.x - sa * k->normal.y, ca * k->normal.y + sa * k->normal.x };
                const Vec2 l = k->points[j];
                const Vec2 plane = { pa.x + (ca * k->point.x - sa * k->point.y), pa.y + (ca * k->point.y + sa * k->point.x) };
                p = (Vec2) { pb.x + (cb * l.x - sb * l.y), pb.y + (cb * l.y + sb * l.x) };
                separation = (p.y - plane.y) * n.y + (p.x - plane.x) * n.x - k->radius_a - k->radius_b;
            } else if (k->type == 2) {
                n = (Vec2) { cb * k->normal.x - sb * k->normal.y, cb * k->normal.y + sb * k->normal.x };
                const Vec2 l = k->points[j];
                const Vec2 plane = { pb.x + (cb * k->point.x - sb * k->point.y), pb.y + (cb * k->point.y + sb * k->point.x) };
                p = (Vec2) { pa.x + (ca * l.x - sa * l.y), pa.y + (ca * l.y + sa * l.x) };
                separation = (p.y - plane.y) * n.y + (p.x - plane.x) * n.x - k->radius_a - k->radius_b;
                n = (Vec2) { -n.x, -n.y };
            } else if (k->type == 0) {
                const Vec2 l = k->points[0];
                const Vec2 q = { pa.x + (ca * k->point.x - sa * k->point.y), pa.y + (ca * k->point.y + sa * k->point.x) };
                const Vec2 r = { pb.x + (cb * l.x - sb * l.y), pb.y + (cb * l.y + sb * l.x) };
                n = (Vec2) { r.x - q.x, r.y - q.y };
                float dot = n.y * n.y + n.x * n.x;
                const float length = __builtin_sqrtf(dot);
                if (!(length < 0x1p-23f)) {
                    const float inverse = 1.0f / length;
                    const Vec2 u = { n.x * inverse, n.y * inverse };
                    dot = n.y * u.y + n.x * u.x;
                    n = u;
                }
                separation = dot - k->radius_a - k->radius_b;
                p = (Vec2) { (q.x + r.x) * 0.5f, (q.y + r.y) * 0.5f };
            }
            if (separation < least) least = separation;

            float push = (separation + 0.005f) * 0.2f;
            if (push >= 0) continue;            // apart: an impulse of zero changes nothing
            if (push < -0.2f) push = -0.2f;
            const Vec2 ra = { p.x - a.c.x, p.y - a.c.y }, rb = { p.x - b.c.x, p.y - b.c.y };
            const float arm_a = ra.x * n.y - ra.y * n.x, arm_b = rb.x * n.y - rb.y * n.x;
            float mass = k->mass_a + k->mass_b;
            mass += k->inertia_a * arm_a * arm_a;
            mass += k->inertia_b * arm_b * arm_b;
            if (!(mass > 0)) continue;
            const float impulse = -push / mass;
            const Vec2 i = { impulse * n.x, impulse * n.y };
            a.c.x -= k->mass_a * i.x;
            a.c.y -= k->mass_a * i.y;
            a.a -= k->inertia_a * (ra.x * i.y - ra.y * i.x);
            b.c.x += k->mass_b * i.x;
            b.c.y += k->mass_b * i.y;
            b.a += k->inertia_b * (rb.x * i.y - rb.y * i.x);
        }
        *at_a = a;
        *at_b = b;
    }
    return least >= -0.015f;
}

#ifdef ABSPACE_CHECKS
// Test builds let the original solve a copy and compare every bit.
static int (*original)(Solver *);
static int compared(Solver *s) {
    static Position before[512], theirs[512];
    int used = 0;
    for (int i = 0; i < s->count; i++) {
        if (s->constraints[i].a >= used) used = s->constraints[i].a + 1;
        if (s->constraints[i].b >= used) used = s->constraints[i].b + 1;
    }
    if (used > 512) return solve_positions(s);
    static unsigned rounds, bad;
    memcpy(before, s->positions, used * sizeof(Position));
    const int r = original(s);
    memcpy(theirs, s->positions, used * sizeof(Position));
    memcpy(s->positions, before, used * sizeof(Position));
    const int mine = solve_positions(s);
    if (r != mine || memcmp(theirs, s->positions, used * sizeof(Position))) {
        if (bad++ < 10) for (int i = 0; i < used; i++) if (memcmp(&theirs[i], &s->positions[i], sizeof(Position))) {
            l_error("physics: body %d of %d is at %.9g %.9g %.9g, not %.9g %.9g %.9g", i, used, s->positions[i].c.x,
                    s->positions[i].c.y, s->positions[i].a, theirs[i].c.x, theirs[i].c.y, theirs[i].a);
            break;
        }
    }
    if (!(++rounds % 5000)) l_info("PHYSICSTEST rounds %u bad %u", rounds, bad);
    return mine;
}
#endif

// ---- Contacts on all cores.  At the start of a step the engine goes over all pairs of
// things near each other and works out where they touch.  That is pure geometry: two shapes
// and their places in, one manifold out.  It is done here first, by this thread and a helper
// on each other core; then the engine's own loop runs as ever, in its order and with its
// callbacks, and is handed the results.
typedef struct { uint32_t w[16]; } Manifold;
typedef struct Contact Contact;
typedef void Evaluate(Contact *, Manifold *, const void *, const void *);
struct Contact {
    Evaluate *const *vtable;
    uint32_t flags;
    Contact *prev, *next;
    uint8_t nodes[32];
    const uint8_t *fixture[2];
    int32_t child[2];
    Manifold manifold;
};
_Static_assert(offsetof(Contact, fixture) == 48 && offsetof(Contact, manifold) == 64, "layout");
enum { ITEMS = 512, FEW = 12, CHUNK = 4 };
static struct { Contact *contact; const uint8_t *body[2]; Manifold out; } item[ITEMS];
static uint32_t work, finished;                     // work: how many << 16 | the next one
static int items, taken;
static uint32_t fpscr;
static SceUID wake = -1;
static int helpers;
static void (*engine_collide)(uint8_t *manager);

static void work_on(void) {
    for (;;) {
        const uint32_t w = __atomic_fetch_add(&work, CHUNK, __ATOMIC_ACQ_REL);
        const uint32_t total = w >> 16, from = w & 0xffff;
        if (from >= total) return;
        const uint32_t to = from + CHUNK < total ? from + CHUNK : total;
        for (uint32_t i = from; i < to; i++) {
            Contact *c = item[i].contact;
            item[i].out = c->manifold;              // not every field is always written
            c->vtable[0](c, &item[i].out, item[i].body[0] + 12, item[i].body[1] + 12);
        }
        __atomic_fetch_add(&finished, to - from, __ATOMIC_RELEASE);
    }
}

static int helper(unsigned size, void *arg) {
    (void) size; (void) arg;
    for (;;) {
        if (sceKernelWaitSema(wake, 1, NULL) < 0) return 0;
        __asm__ volatile("vmsr fpscr, %0" :: "r"(__atomic_load_n(&fpscr, __ATOMIC_RELAXED)));      // rounds as the game does
        work_on();
    }
}

static inline bool moves(const uint8_t *body) { return (*(const uint16_t *) (body + 4) & 2) && *(const uint32_t *) body; }

static void collide(uint8_t *manager) {
    const uint8_t *const tree = *(const uint8_t **) (manager + 4);
    int n = 0;
    for (Contact *c = *(Contact **) (manager + 60); c && n < ITEMS; c = c->next) {
        __builtin_prefetch(c->next);
        const uint8_t *const fa = c->fixture[0], *const fb = c->fixture[1];
        const uint8_t *const a = *(const uint8_t **) (fa + 8), *const b = *(const uint8_t **) (fb + 8);
        if ((!moves(a) && !moves(b)) || (c->flags & 8) || fa[38] || fb[38]) continue;     // asleep, to be filtered, sensors
        const float *const ba = (const float *) (tree + 36 * *(const int32_t *) (*(const uint8_t **) (fa + 24) + 28 * c->child[0] + 24));
        const float *const bb = (const float *) (tree + 36 * *(const int32_t *) (*(const uint8_t **) (fb + 24) + 28 * c->child[1] + 24));
        if (bb[0] - ba[2] > 0 || bb[1] - ba[3] > 0 || ba[0] - bb[2] > 0 || ba[1] - bb[3] > 0) continue;
        item[n].contact = c;
        item[n].body[0] = a;
        item[n].body[1] = b;
        n++;
    }
    items = taken = 0;
    if (n >= FEW) {
        uint32_t mode;
        __asm__ volatile("vmrs %0, fpscr" : "=r"(mode));
        __atomic_store_n(&fpscr, mode, __ATOMIC_RELAXED);
        __atomic_store_n(&finished, 0, __ATOMIC_RELAXED);
        __atomic_store_n(&work, (uint32_t) n << 16, __ATOMIC_RELEASE);
        sceKernelSignalSema(wake, helpers);
        work_on();
        while (__atomic_load_n(&finished, __ATOMIC_ACQUIRE) != (uint32_t) n) __asm__ volatile("yield");
        items = n;
    }
    engine_collide(manager);
    items = 0;
}

// Where the engine works out a contact.
static void evaluate(Contact *c, Manifold *out, const void *at_a, const void *at_b) {
    for (int i = taken; i < items; i++)
        if (item[i].contact == c) {
            taken = i + 1;
#ifdef ABSPACE_CHECKS
            static unsigned rounds, bad;
            Manifold right = *out;
            c->vtable[0](c, &right, at_a, at_b);
            if (memcmp(&right, &item[i].out, sizeof(right))) bad++;
            if (!(++rounds % 20000)) l_info("CONTACTTEST contacts %u bad %u", rounds, bad);
#endif
            *out = item[i].out;
            return;
        }
    c->vtable[0](c, out, at_a, at_b);
}

static void contacts_install(so_module *mod) {
    enum { COLLIDE = 0x48d6e4, EVALUATE = 0x49657c };
    static const uint32_t start[3] = { 0xe92d43f8, 0xe1a07000, 0xe590403c };
    static const uint32_t call[6] = { 0xe598c000, 0xe1a01004, 0xe1a0200e, 0xe1a00008, 0xe59cc000, 0xe12fff3c };
    const uint32_t base = (uint32_t) mod->text_base, to = (uint32_t) (uintptr_t) evaluate;
    if (memcmp((void *) (base + COLLIDE), start, sizeof(start)) || memcmp((void *) (base + EVALUATE), call, sizeof(call))) {
        l_warn("physics: unknown contact code; keeping it");
        return;
    }
    uint32_t *old = (uint32_t *) so_alloc_code(mod, 16);
    if (!old) return;
    wake = sceKernelCreateSema("contacts", 0, 0, 8, NULL);
    for (int i = 0; i < 2 && wake >= 0; i++) {
        SceUID thread = sceKernelCreateThread("contacts", helper, 64, 0x4000, 0, i ? SCE_KERNEL_CPU_MASK_USER_2 : SCE_KERNEL_CPU_MASK_USER_1, NULL);
        if (thread >= 0 && sceKernelStartThread(thread, 0, NULL) >= 0) helpers++;
    }
    if (!helpers) {
        l_warn("physics: no helper thread");
        return;
    }
    const uint32_t go_on[4] = { start[0], start[1], 0xe51ff004u, base + COLLIDE + 8 };
    so_write(old, go_on, sizeof(go_on));
    engine_collide = (void *) old;
    // mov r1, r4; mov r2, lr; mov r0, r8; movw ip, #to; movt ip, #to; blx ip
    const uint32_t mine[6] = { call[1], call[2], call[3], 0xe300c000u | (to & 0xf000) << 4 | (to & 0xfff),
                               0xe340c000u | (to >> 28) << 16 | (to >> 16 & 0xfff), call[5] };
    so_write((void *) (base + EVALUATE), mine, sizeof(mine));
    const uint32_t jump[2] = { 0xe51ff004u, (uint32_t) (uintptr_t) collide };
    so_write((void *) (base + COLLIDE), jump, sizeof(jump));
}

void physics_install(so_module *mod) {
    // Offsets in the supported .so; the code there is checked before use.
    enum { SOLVE = 0x4a5584, TIMER_START = 0x4a1470, TIMER_RESET = 0x4a14b8, TIMER_READ = 0x4a14fc };
    static const uint32_t solve[4] = { 0xe92d4ff0, 0xed2d8b10, 0xe1a07000, 0xe5900030 };
    static const uint32_t timer[4] = { 0xe92d4010, 0xe24dd008, 0xe1a04000, 0xe3a01000 };
    const uint32_t base = (uint32_t) mod->text_base;
    if (mod->text_size < SOLVE + 64 || memcmp((void *) (base + SOLVE), solve, sizeof(solve)) ||
        memcmp((void *) (base + TIMER_START), timer, sizeof(timer)) || memcmp((void *) (base + TIMER_RESET), timer, sizeof(timer)) ||
        memcmp((void *) (base + TIMER_READ), timer, sizeof(timer))) {
        l_warn("physics: unknown code; keeping it");
        return;
    }
    uintptr_t to = (uintptr_t) solve_positions;
#ifdef ABSPACE_CHECKS
    uint32_t *old = (uint32_t *) so_alloc_code(mod, 16);
    if (old) {
        const uint32_t start[4] = { solve[0], solve[1], 0xe51ff004u, base + SOLVE + 8 };
        so_write(old, start, sizeof(start));
        original = (void *) old;
        to = (uintptr_t) compared;
    }
#endif
    const uint32_t jump[2] = { 0xe51ff004u, (uint32_t) to };
    so_write((void *) (base + SOLVE), jump, sizeof(jump));
    // Box2D times its own parts for a profile that nothing shows: several clock reads
    // for every group of touching things.  The timers return 0.
    static const uint32_t none[2] = { 0xe3a00000u, 0xe12fff1eu };       // mov r0, #0; bx lr
    so_write((void *) (base + TIMER_START), &none[1], 4);
    so_write((void *) (base + TIMER_RESET), &none[1], 4);
    so_write((void *) (base + TIMER_READ), none, sizeof(none));
    contacts_install(mod);
    l_success("physics: native contact solver");
}
