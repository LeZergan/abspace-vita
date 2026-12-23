// The scripts call the engine some 250 times per frame, and the engine's side of it takes
// longer than what most of these calls do: it asks Lua's registry for its own object, copies
// the function's three bound values one by one over the stack, and each argument is looked at
// twice.  These do it directly; whatever is not plain goes the original way, errors included.
#include "draw.h"
#include "lookup.h"
#include "physics.h"
#include "reimpl/compat_extra.h"
#include "reimpl/fast_sincos.h"
#include "utils/logger.h"

#include <so_util/so_util.h>
#include <string.h>

#define AT(p, off, type) (*(__typeof__(type) *) ((uint8_t *) (p) + (off)))

typedef struct { uint32_t v; int tt; } Value;
typedef struct Node { Value val, key; struct Node *next; } Node;
enum { LIGHT = 2, NUMBER = 3, USERDATA = 7 };

// ---- The object behind a lua_State, and the values bound to the running function
static void (*fetch_original)(uint8_t *L, uint32_t *object, uint32_t *bound);

static uint32_t registered(uint8_t *L) {
    static struct { uint8_t *L, *registry; Node *nodes, *node; } last;
    uint8_t *const registry = AT(AT(L, 16, uint8_t *), 92, uint8_t *);      // of the kind Table, see lua_fast.c
    Node *const nodes = AT(registry, 16, Node *);
    if (last.L != L || last.registry != registry || last.nodes != nodes || last.node->key.tt != LIGHT || last.node->key.v != (uint32_t) (uintptr_t) L) {
        Node *n = nodes, *const end = nodes + (1u << AT(registry, 7, uint8_t));
        while (n < end && !(n->key.tt == LIGHT && n->key.v == (uint32_t) (uintptr_t) L && n->val.tt)) n++;
        if (n == end) return 0;
        last.L = L; last.registry = registry; last.nodes = nodes; last.node = n;
    }
    const Value *const v = &last.node->val;
    return v->tt == LIGHT ? v->v : v->tt == USERDATA ? v->v + 24 : 0;
}

static void fetch(uint8_t *L, uint32_t *object, uint32_t *bound) {
    const uint8_t *const closure = *AT(AT(L, 20, uint8_t *), 4, const uint8_t **);
    uint32_t values[3] = { 0, 0, 0 };
    const int n = closure[7];
    for (int i = 0; i < 3 && i < n; i++) {
        const Value *const v = (const Value *) (closure + 20) + i;
        values[i] = v->tt == LIGHT ? v->v : v->tt == USERDATA ? v->v + 24 : 0;
    }
    const uint32_t mine = registered(L);
#ifdef ABSPACE_CHECKS
    static unsigned calls, bad;
    fetch_original(L, object, bound);
    if (*object != mine || memcmp(bound, values, 12)) bad++;
    if (!(++calls % 50000)) l_info("BINDTEST calls %u bad %u", calls, bad);
#endif
    if (!mine) { fetch_original(L, object, bound); return; }
    *object = mine;
    memcpy(bound, values, 12);
}

// ---- Arguments.  Not C: the originals throw exceptions, which cannot pass a frame of ours.
void *binding_slow[3];
#define ARGUMENT(name, type, get, slow) \
    __attribute__((naked)) static void name(void) { \
        __asm__("ldr    r3, [r0, #8]\n"         /* the lua_State */ \
            "cmp    r1, #0\n" \
            "ble    1f\n" \
            "ldr    r2, [r3, #12]\n"            /* base */ \
            "ldr    r3, [r3, #8]\n"             /* top */ \
            "add    r2, r2, r1, lsl #3\n" \
            "cmp    r2, r3\n" \
            "bhi    1f\n" \
            "ldr    r3, [r2, #-4]\n" \
            "cmp    r3, #" #type "\n" \
            "bne    1f\n" \
            "ldr    r0, [r2, #-8]\n" \
            get \
            "bx     lr\n" \
            "1: ldr ip, =binding_slow\n" \
            "ldr    pc, [ip, #" #slow "]\n" \
            ".ltorg\n"); \
    }
ARGUMENT(argument_number, 3, "", 0)
ARGUMENT(argument_string, 4, "add r0, r0, #16\n", 4)
ARGUMENT(argument_boolean, 1, "cmp r0, #0\nmovne r0, #1\n", 8)

// ---- setRenderState(x, y, scale x, scale y, angle, pivot x, pivot y, alpha), ninety times per frame
static int (*render_state_original)(uint8_t *scene, uint8_t *state);

// a: gfx, how many, the values
static void run_state(const uint32_t *a) {
    uint8_t *const gfx = (uint8_t *) (uintptr_t) a[0];
    const uint32_t n = a[1];
    a += 2;
    uint32_t *const st = AT(AT(gfx, 0, uint8_t *), 96, uint32_t *(*)(void *))(gfx);
    if (n < 2) return;
    st[8] = a[0]; st[9] = a[1];
    if (n > 3) { st[10] = a[2]; st[11] = a[3]; }
    if (n > 4) {
        float turn, s, c;
        memcpy(&turn, &a[4], 4);
        fast_sincosf(turn, &s, &c);
        st[18] = a[4];
        memcpy(&st[4], &c, 4); st[7] = st[4];
        memcpy(&st[5], &s, 4); st[6] = st[5] ^ 0x80000000u;
    }
    if (n > 6) { st[12] = a[5]; st[13] = a[6]; }
    if (n > 7) st[16] = a[7];
}

static int render_state(uint8_t *scene, uint8_t *state) {
    uint8_t *const L = AT(state, 8, uint8_t *);
    const Value *const v = AT(L, 12, const Value *);
    const int n = AT(L, 8, const Value *) - v;
    bool plain = true;                          // a scale or a pivot without its other half is ignored
    for (int i = 0; i < n && i < 8; i++) if (v[i].tt != NUMBER) plain = false;
    if (!plain) { draw_sync(); return render_state_original(scene, state); }
    uint32_t values[10], count = n > 8 ? 8 : n;
    values[0] = AT(scene, 124, uint32_t);
    values[1] = count;
    for (uint32_t i = 0; i < count; i++) values[2 + i] = v[i].v;
    bool later = draw_open;
#ifdef ABSPACE_CHECKS
    static unsigned turn;
    if (later && !(++turn & 7)) { draw_sync(); later = false; }     // some are compared
#endif
    if (later) {
        memcpy(draw_note(run_state, 2 + count), values, (2 + count) * 4);
        draw_noted(false);
        return 0;
    }
#ifdef ABSPACE_CHECKS
    static unsigned calls, bad;
    uint8_t *const gfx = AT(scene, 124, uint8_t *);
    uint32_t *const st = AT(AT(gfx, 0, uint8_t *), 96, uint32_t *(*)(void *))(gfx);
    uint32_t before[39], mine[39];
    memcpy(before, st, sizeof(before));
    run_state(values);
    memcpy(mine, st, sizeof(mine));
    memcpy(st, before, sizeof(before));
    render_state_original(scene, state);
    if (memcmp(mine, st, sizeof(mine)) && bad++ < 12)
        for (int i = 0; i < 39; i++) if (mine[i] != st[i]) l_warn("STATETEST word %d: %08x, not %08x (was %08x); %d values, angle %08x", i, (unsigned) mine[i], (unsigned) st[i], (unsigned) before[i], n, (unsigned) (n > 4 ? values[6] : 0));
    if (!(++calls % 500)) l_info("STATETEST calls %u bad %u", calls, bad);
#else
    run_state(values);
#endif
    return 0;
}

// ---- Functions that begin with an object's name.  The engine makes a string of its own of
// it, twice, and then looks the object up; the object is found by the script's text here, and
// the function gets the very name it is filed under.
static uint32_t base;
static int (*name_get_original)(uint8_t *L), (*name_number_original)(uint8_t *L), (*name_two_original)(uint8_t *L);
static uint32_t (*call_named(uint8_t *L, int numbers, uint32_t **args))(uint32_t, const void *, uint32_t, uint32_t) {
    static const uint32_t known[] = {
        0x6ee8c, 0x6c480, 0x6c4bc,              // getAngle, getAngularVelocity, getVelocity
        0x79f30, 0x6c6d8, 0x7a1ac,              // setSpriteRotation, setLinearDamping, setRotation
        0x797c4,                                // setPosition
    };
    uint8_t *const closure = *AT(AT(L, 20, uint8_t *), 4, uint8_t **);
    const Value *const up = (const Value *) (closure + 20), *const v = AT(L, 12, const Value *);
    if (closure[7] != 3 || up[0].tt != LIGHT || up[1].tt != LIGHT || up[2].v || AT(L, 8, const Value *) - v < 1 + numbers || v[0].tt != 4) return NULL;
    for (int i = 1; i <= numbers; i++) if (v[i].tt != NUMBER) return NULL;
    unsigned k = 0;
    while (k < sizeof(known) / 4 && known[k] + base != up[1].v) k++;
    if (k == sizeof(known) / 4) return NULL;
    const char *const text = (const char *) (uintptr_t) v[0].v + 16;
    void *const root = AT((uintptr_t) up[0].v, 456 + 8, void *);
    uint8_t *const node = root ? tree_get_text(root, text, AT(text, -4, uint32_t)) : NULL;
    if (!node) return NULL;
    *args = (uint32_t *) (node + 16);
    return (uint32_t (*)(uint32_t, const void *, uint32_t, uint32_t)) (uintptr_t) up[1].v;
}

static int name_get(uint8_t *L) {
    uint32_t *name;
    uint32_t (*const f)(uint32_t, const void *, uint32_t, uint32_t) = call_named(L, 0, &name);
    if (!f) return name_get_original(L);
    const uint32_t self = ((const Value *) (*AT(AT(L, 20, uint8_t *), 4, uint8_t **) + 20))->v;
    const uint32_t r = f(self, name, 0, 0);
#ifdef ABSPACE_CHECKS
    static unsigned calls, bad, moving;
    const bool busy = step_busy();              // the solver changes speeds meanwhile
    name_get_original(L);
    const Value *const theirs = AT(L, 8, const Value *) - 1;
    if (theirs->tt != NUMBER) bad++;
    else if (theirs->v != r) { if (busy) moving++; else bad++; }
    if (!(++calls % 1000)) l_info("NAMETEST calls %u bad %u, changed meanwhile %u", calls, bad, moving);
#else
    Value *const top = AT(L, 8, Value *);
    top->v = r;
    top->tt = NUMBER;
    AT(L, 8, Value *) = top + 1;
#endif
    return 1;
}
static int name_number(uint8_t *L) {
    uint32_t *name;
    uint32_t (*const f)(uint32_t, const void *, uint32_t, uint32_t) = call_named(L, 1, &name);
    if (!f) return name_number_original(L);
    f(((const Value *) (*AT(AT(L, 20, uint8_t *), 4, uint8_t **) + 20))->v, name, AT(L, 12, const Value *)[1].v, 0);
    return 0;
}
static int name_two(uint8_t *L) {
    uint32_t *name;
    uint32_t (*const f)(uint32_t, const void *, uint32_t, uint32_t) = call_named(L, 2, &name);
    if (!f) return name_two_original(L);
    f(((const Value *) (*AT(AT(L, 20, uint8_t *), 4, uint8_t **) + 20))->v, name, AT(L, 12, const Value *)[1].v, AT(L, 12, const Value *)[2].v);
    return 0;
}

void binding_install(so_module *mod) {
    base = (uint32_t) mod->text_base;
    // All of these begin with a push and something else that can be moved
    static const struct { uint32_t at, code[2]; void *to, *old; } hooks[] = {
        { 0x2ff9b0, { 0xe92d41f0, 0xe1a05000 }, fetch, &fetch_original },
        { 0x2fc644, { 0xe92d4ff0, 0xe1a04000 }, argument_number, &binding_slow[0] },
        { 0x2fcd14, { 0xe92d4ff0, 0xe1a04000 }, argument_string, &binding_slow[1] },
        { 0x2fcacc, { 0xe92d4ff0, 0xe1a04000 }, argument_boolean, &binding_slow[2] },
        { 0x5e3fc,  { 0xe92d41f0, 0xe1a04000 }, render_state, &render_state_original },
        { 0x5c8e4,  { 0xe92d43f0, 0xe24dd02c }, name_get, &name_get_original },
        { 0x5c9e4,  { 0xe92d43f0, 0xe24dd02c }, name_number, &name_number_original },
        { 0x5ce3c,  { 0xe92d47f0, 0xe24dd028 }, name_two, &name_two_original },
    };
    enum { N = sizeof(hooks) / sizeof(*hooks) };
    for (unsigned i = 0; i < N; i++)
        if (memcmp((void *) (base + hooks[i].at), hooks[i].code, 8)) {
            l_warn("binding: unknown code at %x; keeping the original", (unsigned) hooks[i].at);
            return;
        }
    uint32_t *old = (uint32_t *) so_alloc_code(mod, N * 16);
    if (!old) return;
    for (unsigned i = 0; i < N; i++, old += 4) {
        const uint32_t go_on[4] = { hooks[i].code[0], hooks[i].code[1], 0xe51ff004u, base + hooks[i].at + 8 };
        so_write(old, go_on, sizeof(go_on));
        *(void **) hooks[i].old = old;
        const uint32_t jump[2] = { 0xe51ff004u, (uint32_t) (uintptr_t) hooks[i].to };
        so_write((void *) (base + hooks[i].at), jump, sizeof(jump));
    }
    l_success("binding: native path installed");
}
