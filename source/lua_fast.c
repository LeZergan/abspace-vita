// Half of every frame goes into the game's Lua scripts, and the interpreter in the .so
// was built for size of source, not for a 333 MHz Cortex-A9.  Its main loop is entered
// here instead: the plain cases of the common instructions run below, and anything else
// (metamethods that are functions, errors, new table slots, C calls, hooks, closures)
// goes back to the original loop, which does that one instruction and comes here again.
// Compiled as ARM code, without -ffast-math (see CMakeLists.txt).
// Results are the same, bit for bit; layouts are those of Lua 5.1 with float numbers.
#include "lua_fast.h"
#include "physics.h"
#include "utils/logger.h"

#include <stdbool.h>
#include <stdint.h>
#include <math.h>
#include <string.h>

enum { NIL, BOOLEAN, LIGHT, NUMBER, STRING, TABLE, FUNCTION, USERDATA };

typedef struct String { void *next; uint8_t tt, marked, reserved, pad; uint32_t hash, len; } String;
typedef struct Value {
    union { float n; int b; uint32_t raw; String *s; struct Table *t; struct Closure *f; struct Udata *u; } v;
    int tt;
} Value;
typedef struct Node { Value val, key; struct Node *next; } Node;
typedef struct Table {
    void *next; uint8_t tt, marked, flags, lsize;
    struct Table *meta; Value *array; Node *node, *lastfree; void *gclist; int size;
} Table;
typedef struct Udata { void *next; uint8_t tt, marked, pad[2]; Table *meta, *env; uint32_t len; } Udata;
typedef struct UpVal { void *next; uint8_t tt, marked, pad[2]; Value *v; } UpVal;
typedef struct Proto {
    void *next; uint8_t tt, marked, pad[2]; Value *k; const uint32_t *code; struct Proto **p; int *lines; void *locvars, *upnames;
    String *source; int n[8]; void *gclist; uint8_t nups, params, vararg, stack;
} Proto;
typedef struct Closure {
    void *next; uint8_t tt, marked, is_c, nups; void *gclist; Table *env;
    union { Proto *p; void *c; } u; UpVal *up[1];
} Closure;
typedef struct Call { Value *base, *func, *top; const uint32_t *savedpc; int wanted, tailcalls; } Call;
typedef struct Global { void *head[40]; String *names[17]; } Global;    // names: "__index", ...
typedef struct State {
    void *next; uint8_t tt, marked, status, pad; Value *top, *base; Global *g; Call *ci; const uint32_t *savedpc;
    Value *stack_last, *stack; Call *end_ci, *base_ci; int stacksize, size_ci; uint16_t depth, base_depth;
    uint8_t hookmask, allowhook, pad2[2]; int hookcount0, hookcount; void *hook; Value gt, env; UpVal *open;
} State;
#define AT(type, field, at) _Static_assert(__builtin_offsetof(type, field) == at, #type "." #field)
AT(Table, size, 28); AT(Node, next, 16); AT(Proto, vararg, 74); AT(Closure, up, 20); AT(State, hookmask, 56);
AT(State, open, 88); AT(Global, names, 160); AT(Call, tailcalls, 20); AT(Proto, source, 32);

// The original's stack frame, as far as it is shared
typedef struct Frame { uint32_t a[4]; Value *k; Closure *cl; int depth; } Frame;

static uint32_t lua_next_c, lua_ipairs_c;   // the C functions behind pairs() and ipairs()

static inline const Value *get_string(const Table *t, const String *s) {
    const Node *n = &t->node[s->hash & ((1u << t->lsize) - 1)];
    do {
        if (n->key.v.s == s && n->key.tt == STRING) return &n->val;
        n = n->next;
    } while (n);
    return NULL;
}

// The value for a key, metatables included as long as they lead to tables.
// NULL: let the original find out.
static const Value nil_value;
static inline const Value *lookup(const State *L, const Value *o, const Value *key) {
    if (key->tt == STRING) {
        const String *s = key->v.s;
        for (int hops = 0; hops < 16; hops++) {
            const Table *meta;
            if (__builtin_expect(o->tt == TABLE, 1)) {
                const Value *v = get_string(o->v.t, s);
                if (v && v->tt != NIL) return v;
                meta = o->v.t->meta;
                if (!meta || (meta->flags & 1)) return &nil_value;
            } else if (o->tt == USERDATA) {
                meta = o->v.u->meta;
                if (!meta) return NULL;
            } else return NULL;
            o = get_string(meta, L->g->names[0]);
            if (!o || o->tt != TABLE) return NULL;
        }
        return NULL;
    }
    if (key->tt == NUMBER && o->tt == TABLE) {
        const Table *t = o->v.t;
        float f = key->v.n;
        int i = (int) f;
        if ((float) i != f || (unsigned) (i - 1) >= (unsigned) t->size) return NULL;
        const Value *v = &t->array[i - 1];
        return v->tt != NIL || !t->meta ? v : NULL;
    }
    return NULL;
}

#ifdef ABSPACE_CHECKS
static void watch_sees(void);
#define STORE_SEEN watch_sees()
#else
#define STORE_SEEN ((void) 0)
#endif
// Writes into a slot that exists already; false: the original has to do it.
static inline bool store(Value *o, const Value *key, const Value *val) {
    STORE_SEEN;
    if (o->tt != TABLE) return false;
    Table *t = o->v.t;
    Value *slot;
    if (key->tt == STRING) {
        slot = (Value *) get_string(t, key->v.s);
        if (!slot) return false;
    } else if (key->tt == NUMBER) {
        float f = key->v.n;
        int i = (int) f;
        if ((float) i != f || (unsigned) (i - 1) >= (unsigned) t->size) return false;
        slot = &t->array[i - 1];
    } else return false;
    if (slot->tt == NIL && t->meta) return false;
    if (val->tt >= STRING && (val->v.s->marked & 3) && (t->marked & 4)) return false;   // for the collector
    *slot = *val;
    t->flags = 0;
    return true;
}

// next(t, key) for pairs(): the slot after `key`, 0 at the end, -1 for the original.
// Slots count through the array, then the nodes.
static int after(const Table *t, const Value *key) {
    static uint32_t hint[64];               // where the last step of a loop ended
    uint32_t nodes = 1u << t->lsize, i;
    if (key->tt == NIL) i = 0;
    else {
        uint32_t *h = &hint[((uint32_t) (uintptr_t) key >> 3) & 63], at = *h;
        i = 0;
        if (key->tt == NUMBER) {
            int k = (int) key->v.n;
            if ((float) k == key->v.n && (unsigned) (k - 1) < (unsigned) t->size) i = k;
        }
        if (!i) {
            if (at < nodes && t->node[at].key.v.raw == key->v.raw && t->node[at].key.tt == key->tt) i = t->size + at + 1;
            else if (key->tt == STRING) {
                const Value *v = get_string(t, key->v.s);
                if (!v) return -1;
                i = t->size + (uint32_t) ((const Node *) v - t->node) + 1;
            } else return -1;
        }
    }
    for (; i < (uint32_t) t->size; i++) if (t->array[i].tt != NIL) return i + 1;
    for (i -= t->size; i < nodes; i++)
        if (t->node[i].val.tt != NIL) {
            hint[((uint32_t) (uintptr_t) key >> 3) & 63] = i;
            return t->size + i + 1;
        }
    return 0;
}

// The first used slot from slot i on, 0 at the end.
static inline int used_from(const Table *t, uint32_t i) {
    const uint32_t nodes = 1u << t->lsize, size = t->size;
    for (; i < size; i++) if (t->array[i].tt != NIL) return i + 1;
    for (i -= size; i < nodes; i++) if (t->node[i].val.tt != NIL) return size + i + 1;
    return 0;
}

// ---- Loops that go over everything in the level, every frame, to find that there is
// nothing to do.  In a big level that is a tenth of the frame.  The loops below are known by
// a hash of their code and constants; for them it is asked here whether the script would do
// anything at all with the next thing, and if not, the loop goes on to the one after it.
// Whatever is not plain (a missing field that a metatable might know, an odd type) counts
// as work, so the script itself deals with it.
enum { OBJECTS, FIELDS_DRAW, THEME_SPRITES, EVENTS, LOOPS };
enum { P_OBJECTS, P_FROZEN, P_DEFENCE, P_RADIATION, P_FIELDS, P_THEME, P_EVENTS, PROTOS };
static const struct { uint16_t line, size, consts; uint32_t hash; } known[PROTOS] = {
    { 3133, 89, 23, 0xf53b5f09 }, { 3119, 21, 9, 0x9912b3f9 }, { 3103, 51, 11, 0x3272965a }, { 51, 94, 21, 0xa0051dc9 },
    { 111, 73, 25, 0x73cb084e }, { 3531, 56, 18, 0x8053ff04 }, { 3295, 83, 19, 0xbe35c0f6 },
};
static const struct { uint8_t proto, at; } loops[LOOPS] = { { P_OBJECTS, 86 }, { P_FIELDS, 70 }, { P_THEME, 53 }, { P_EVENTS, 61 } };
static struct {
    const uint32_t *pc;                     // of the loop's instruction; NULL: not this one
    const Value *k, *defence, *frozen, *radiation;      // constants of the functions involved
    Table *env, *radiation_env;
} loop[LOOPS];

static bool is_known(const Proto *p, int which) {
    if (p->n[6] != known[which].line || p->n[2] != known[which].size || p->n[1] != known[which].consts) return false;
    uint32_t h = 2166136261u;
    for (int i = 0; i < p->n[2]; i++) h = (h ^ p->code[i]) * 16777619u;
    for (int i = 0; i < p->n[1]; i++) {
        const Value *k = &p->k[i];
        h = (h ^ (k->tt == STRING ? k->v.s->hash : k->tt == NUMBER ? k->v.raw : 0)) * 16777619u;
    }
    return h == known[which].hash;
}

static inline const Proto *script(const Value *v) { return v->tt == FUNCTION && !v->v.f->is_c ? v->v.f->u.p : NULL; }

// At the start of any loop: is it one of them?
static __attribute__((noinline)) void loop_starts(const Closure *cl, const uint32_t *pc, const Value *base) {
    const Proto *p = cl->u.p;
    for (int i = 0; i < LOOPS; i++) {
        if (loop[i].pc == pc) loop[i].pc = NULL;
        if (pc - p->code != loops[i].at || !is_known(p, loops[i].proto)) continue;
        loop[i].k = p->k;
        loop[i].env = cl->env;
        if (i == OBJECTS) {
            const Proto *frozen = script(cl->up[0]->v), *defence = script(cl->up[1]->v), *radiation = script(&base[3]);
            if (!frozen || !defence || !radiation || !is_known(frozen, P_FROZEN) || !is_known(defence, P_DEFENCE) ||
                !is_known(radiation, P_RADIATION) || cl->up[1]->v->v.f->env != cl->env) continue;
            loop[i].frozen = frozen->k;
            loop[i].defence = defence->k;
            loop[i].radiation = radiation->k;
            loop[i].radiation_env = base[3].v.f->env;
        }
        loop[i].pc = pc;
    }
}

#ifdef ABSPACE_CHECKS
// The script runs all the same, and must not do anything.
static struct { bool on; const uint32_t *pc; Value *slot, will; unsigned idle, bad; } watch;
static void watch_sees(void) { if (watch.on && !watch.slot) { watch.bad++; watch.on = false; } }
static void watch_ends(const uint32_t *pc) {
    if (!watch.on || pc != watch.pc) return;
    if (watch.slot && watch.slot->v.raw != watch.will.v.raw) watch.bad++;
    watch.on = false;
}
#endif

#define TRUE(o) (!((o)->tt == NIL || ((o)->tt == BOOLEAN && !(o)->v.b)))
#define IS_TRUE(o) ((o)->tt == BOOLEAN && (o)->v.b == 1)
#define GET(name, from, key) const Value *name = lookup(L, from, key); if (!name) return false

// `blocks` of blockTable, or NULL
static const Value *blocks_of(const State *L, Table *env, const Value *table, const Value *blocks) {
    const Value e = { { .t = env }, TABLE }, *v = lookup(L, &e, table);
    return v ? lookup(L, v, blocks) : NULL;
}

// Counts a timer down in place; only its own plain field.
static inline bool count_down(const Value *o, const Value *key, float now) {
    Value *slot = (Value *) get_string(o->v.t, key->v.s);
    if (!slot || slot->tt != NUMBER) return false;
#ifdef ABSPACE_CHECKS
    watch.slot = slot;
    watch.will.v.n = now;
#else
    slot->v.n = now;
    o->v.t->flags = 0;
#endif
    return true;
}

// What matters about a kind of block, remembered while one stretch of a loop is skipped
// (nothing else runs in between).
enum { RADIATES = 1, SPAWNS = 2 };
typedef struct { const String *name; int flags; } Kind;
static __attribute__((noinline)) int kind_of(const State *L, const Value *definition, const Value *blocks) {
    const Value *block = lookup(L, blocks, definition), *v;
    if (!block) return -1;
    if (!TRUE(block)) return 0;
    if (!(v = lookup(L, block, &loop[OBJECTS].radiation[4]))) return -1;    // hasRadiationField
    int flags = IS_TRUE(v) ? RADIATES : 0;
    if (!(v = lookup(L, block, &loop[OBJECTS].defence[4]))) return -1;      // tempSpawnDefence
    return TRUE(v) ? flags | SPAWNS : flags;
}

// Would the script leave this one alone?
static inline bool idle(const State *L, int which, const Value *base, const Value *o, const Value *blocks, Kind *kinds) {
    const Value *k = loop[which].k;
    if (o->tt != TABLE) return false;
    if (which == OBJECTS) {
        GET(bird, o, &k[10]);                               // controllable
        if (!IS_TRUE(bird)) {
            GET(drag, o, &k[14]);                           // usingMinorDrag
            bool slow = false;
            if (TRUE(&base[4])) {
                GET(velocity, o, &k[13]);
                if (TRUE(velocity)) {
                    if (velocity->tt != NUMBER) return false;
                    slow = velocity->v.n <= 1.0f;
                }
            }
            if (slow ? !TRUE(drag) : !(drag->tt == BOOLEAN && !drag->v.b)) return false;
        }
        GET(frozen, o, &loop[which].frozen[0]);
        if (TRUE(frozen)) return false;
        GET(cooldown, o, &k[21]);                           // soundCooldown
        if (TRUE(cooldown)) return false;
        GET(definition, o, &k[16]);
        if (!TRUE(definition)) return true;
        if (definition->tt != STRING) return false;
        Kind *kind = &kinds[definition->v.s->hash & 15];
        if (kind->name != definition->v.s) {
            const int flags = kind_of(L, definition, blocks);
            if (flags < 0) return false;
            *kind = (Kind) { definition->v.s, flags };
        }
        if (kind->flags & RADIATES) {
            GET(done, o, &loop[which].radiation[0]);        // doneRadiating
            if (!TRUE(done)) return false;
        }
        if (kind->flags & SPAWNS) {
            GET(done, o, &loop[which].defence[5]);          // noMoreAss
            if (!TRUE(done)) return false;
        }
        return true;
    }
    if (which == FIELDS_DRAW) {
        GET(radius, o, &k[3]);
        if (!TRUE(radius)) return true;
        if (radius->tt != NUMBER) return false;
        if (!(0.0f < radius->v.n)) return true;
        GET(definition, o, &k[5]);
        if (!TRUE(definition)) return true;
        GET(block, blocks, definition);
        GET(field, block, &k[8]);
        return !IS_TRUE(field);
    }
    if (which == THEME_SPRITES) {
        GET(definition, o, &k[4]);
        GET(block, blocks, definition);
        if (block->tt == NIL) return true;
        GET(animations, block, &k[6]);
        if (animations->tt == NIL) return true;
        GET(animation, o, &k[7]);
        if (animation->tt == NIL) return true;
        GET(sub, o, &k[8]);
        if (sub->tt == NIL) return true;
        GET(timer, o, &k[9]);
        if (timer->tt != NUMBER || base[0].tt != NUMBER) return false;
        const float now = timer->v.n - base[0].v.n;
        return !(now < 0.0f) && count_down(o, &k[9], now);
    }
    // EVENTS
    GET(timer, o, &k[6]);
    if (timer->tt != NUMBER || base[0].tt != NUMBER) return false;
    if (timer->v.n <= 0.0f) {
        GET(expired, o, &k[8]);
        if (!TRUE(expired)) return false;
    }
    return count_down(o, &k[6], timer->v.n - base[0].v.n);
}

static inline const Value *value_at(const Table *t, int at) {
    return at <= t->size ? &t->array[at - 1] : &t->node[at - t->size - 1].val;
}

// From slot `at`, the first slot whose thing the script has something to do with; 0: none.
static __attribute__((noinline)) int busy_from(const State *L, int which, const Value *base, const Table *t, int at) {
    const Value *k = loop[which].k, *blocks = NULL;
    Kind kinds[16];
    if (which == OBJECTS) {
        blocks = blocks_of(L, loop[which].env, &loop[which].defence[2], &loop[which].defence[3]);
        const Value *other = blocks_of(L, loop[which].radiation_env, &loop[which].radiation[2], &loop[which].radiation[3]);
        if (!blocks || !other || blocks->tt != TABLE || other->tt != TABLE || blocks->v.t != other->v.t) return at;
        memset(kinds, 0, sizeof(kinds));
    } else if (which != EVENTS) {
        blocks = which == THEME_SPRITES ? blocks_of(L, loop[which].env, &k[2], &k[3]) : blocks_of(L, loop[which].env, &k[6], &k[7]);
        if (!blocks || blocks->tt != TABLE) return at;
    }
#ifdef ABSPACE_CHECKS
    watch.slot = NULL;
    if (at && idle(L, which, base, value_at(t, at), blocks, kinds)) {
        watch.on = true;
        watch.pc = loop[which].pc;
        if (!(++watch.idle % 50000)) l_info("SKIPTEST idle %u bad %u", watch.idle, watch.bad);
    }
    return at;
#endif
    if (which == EVENTS) {                                  // ipairs: up to the first gap
        while (at && idle(L, which, base, &t->array[at - 1], blocks, kinds)) at = at < t->size && t->array[at].tt != NIL ? at + 1 : 0;
        return at;
    }
    while (at && idle(L, which, base, value_at(t, at), blocks, kinds)) at = used_from(t, at);
    return at;
}

#define A   (base + ((i >> 6) & 0xff))
#define RB  (base + (i >> 23))
#define RC  (base + ((i >> 14) & 0x1ff))
#define KB  (i >> 31 ? k + ((i >> 23) & 0xff) : RB)
#define KC  ((i >> 22) & 1 ? k + ((i >> 14) & 0xff) : RC)
#define JUMP(x) ((int) ((x) >> 14) - 131071)
#define FALSE(o) ((o)->tt == NIL || ((o)->tt == BOOLEAN && !(o)->v.b))
#define NEXT { i = *pc; goto *ops[i & 63]; }

// Runs from pc until an instruction that is not for here, and returns that one's address.
#ifdef ABSPACE_TOUCH_SCRIPT
int lua_fast_off;                           // for the comparison in tour.lua
unsigned lua_fast_here, lua_fast_other[64];
#endif
__attribute__((used)) const uint32_t *lua_fast_run(State *L, const uint32_t *pc, Value *base, Frame *frame) {
    static const void *const ops[64] = {
        &&move, &&loadk, &&loadbool, &&loadnil, &&getupval, &&getglobal, &&gettable, &&setglobal, &&setupval, &&settable,
        &&other, &&self, &&add, &&sub, &&mul, &&div, &&other, &&other, &&unm, &&not, &&len, &&other, &&jmp, &&eq, &&lt, &&le,
        &&test, &&testset, &&call, &&other, &&ret, &&forloop, &&forprep, &&tforloop,
        [34 ... 63] = &&other
    };
    const Value *k = frame->k;
    uint32_t i;
#ifdef ABSPACE_TOUCH_SCRIPT
    if (lua_fast_off) return pc;
#endif
    NEXT

move:
    *A = *RB;
    pc++;
    NEXT
loadk:
    *A = k[i >> 14];
    pc++;
    NEXT
loadbool:
    A->v.b = i >> 23;
    A->tt = BOOLEAN;
    pc += (i >> 14) & 0x1ff ? 2 : 1;
    NEXT
loadnil:
    for (Value *a = A, *b = RB; b >= a; b--) b->tt = NIL;
    pc++;
    NEXT
getupval:
    *A = *frame->cl->up[i >> 23]->v;
    pc++;
    NEXT
setupval: {
        UpVal *u = frame->cl->up[i >> 23];
        if (A->tt >= STRING && (A->v.s->marked & 3) && (u->marked & 4)) return pc;
        *u->v = *A;
        pc++;
        NEXT
    }
getglobal: {
        Value env = { { .t = frame->cl->env }, TABLE };
        const Value *v = lookup(L, &env, &k[i >> 14]);
        if (!v) return pc;
        *A = *v;
        pc++;
        NEXT
    }
setglobal: {
        Value env = { { .t = frame->cl->env }, TABLE };
        if (!store(&env, &k[i >> 14], A)) return pc;
        pc++;
        NEXT
    }
gettable: {
        const Value *v = lookup(L, RB, KC);
        if (!v) return pc;
        *A = *v;
        pc++;
        NEXT
    }
settable:
    if (!store(A, KB, KC)) return pc;
    pc++;
    NEXT
self: {
        const Value *v = lookup(L, RB, KC);
        if (!v) return pc;
        Value o = *RB, f = *v, *a = A;
        a[1] = o;
        a[0] = f;
        pc++;
        NEXT
    }
#define ARITH(op) { \
        const Value *b = KB, *c = KC; \
        if (b->tt != NUMBER || c->tt != NUMBER) return pc; \
        Value *a = A; \
        a->v.n = b->v.n op c->v.n; \
        a->tt = NUMBER; \
        pc++; \
        NEXT \
    }
add: ARITH(+)
sub: ARITH(-)
mul: ARITH(*)
div: ARITH(/)
unm:
    if (RB->tt != NUMBER) return pc;
    A->v.n = -RB->v.n;
    A->tt = NUMBER;
    pc++;
    NEXT
not: {
        int f = FALSE(RB);
        A->v.b = f;
        A->tt = BOOLEAN;
        pc++;
        NEXT
    }
len: {
        const Value *b = RB;
        int n;
        if (b->tt == STRING) n = b->v.s->len;
        else if (b->tt == TABLE) {
            const Table *t = b->v.t;
            n = t->size;
            if (n > 0 && t->array[n - 1].tt == NIL) {
                int lo = 0;
                while (n - lo > 1) {
                    int m = (lo + n) / 2;
                    if (t->array[m - 1].tt == NIL) n = m; else lo = m;
                }
                n = lo;
            } else if (t->lsize || t->node->key.tt != NIL) return pc;
        } else return pc;
        A->v.n = (float) n;
        A->tt = NUMBER;
        pc++;
        NEXT
    }
jmp:
    pc += JUMP(i) + 1;
    NEXT
eq: {
        const Value *b = KB, *c = KC;
        int e;
        if (b->tt != c->tt) e = 0;
        else if (b->tt == NUMBER) e = b->v.n == c->v.n;
        else if (b->tt == NIL) e = 1;
        else if (b->v.raw == c->v.raw) e = 1;
        else if (b->tt == TABLE || b->tt == USERDATA) {
            if (b->v.t->meta && c->v.t->meta) return pc;            // both types keep it in the same place
            e = 0;
        } else e = 0;
        pc += e == (int) ((i >> 6) & 0xff) ? JUMP(pc[1]) + 2 : 2;
        NEXT
    }
#define ORDER(op) { \
        const Value *b = KB, *c = KC; \
        if (b->tt != NUMBER || c->tt != NUMBER) return pc; \
        pc += (b->v.n op c->v.n) == (int) ((i >> 6) & 0xff) ? JUMP(pc[1]) + 2 : 2; \
        NEXT \
    }
lt: ORDER(<)
le: ORDER(<=)
test:
    pc += FALSE(A) != (int) ((i >> 14) & 0x1ff) ? JUMP(pc[1]) + 2 : 2;
    NEXT
testset: {
        const Value *b = RB;
        if (FALSE(b) != (int) ((i >> 14) & 0x1ff)) {
            *A = *b;
            pc += JUMP(pc[1]) + 2;
        } else pc += 2;
        NEXT
    }
forloop: {
        Value *a = A;
        float step = a[2].v.n, n = a[0].v.n + step;
        if (step > 0 ? n <= a[1].v.n : a[1].v.n <= n) {
            a[0].v.n = a[3].v.n = n;
            a[3].tt = NUMBER;
            pc += JUMP(i) + 1;
        } else pc++;
        NEXT
    }
forprep: {
        Value *a = A;
        if (a[0].tt != NUMBER || a[1].tt != NUMBER || a[2].tt != NUMBER) return pc;
        a[0].v.n -= a[2].v.n;
        pc += JUMP(i) + 1;
        NEXT
    }
tforloop: {
        Value *a = A;
        if (a[0].tt != FUNCTION || !a[0].v.f->is_c || a[1].tt != TABLE) return pc;
        const uint32_t c = (uint32_t) (uintptr_t) a[0].v.f->u.c;
        const Table *t = a[1].v.t;
        int at, n = (i >> 14) & 0x1ff;
#ifdef ABSPACE_CHECKS
        watch_ends(pc);
#endif
        if (c == lua_next_c) {
            if (a[2].tt == NIL) loop_starts(frame->cl, pc, base);
            at = after(t, &a[2]);
            if (at < 0) return pc;
        } else if (c == lua_ipairs_c && a[2].tt == NUMBER) {
            at = (int) a[2].v.n;
            if (at == 0) loop_starts(frame->cl, pc, base);
            if ((unsigned) at < (unsigned) t->size) at = t->array[at].tt != NIL ? at + 1 : 0;
            else if (t->lsize || t->node->key.tt != NIL) return pc;     // may go on in the other part
            else at = 0;
        } else return pc;
        if (at)
            for (int w = 0; w < LOOPS; w++)
                if (loop[w].pc == pc) {
                    at = busy_from(L, w, base, t, at);
                    break;
                }
        if (!at) { pc += 2; NEXT }
        const Value *v;
        if (at <= t->size) {
            a[3].v.n = (float) at;
            a[3].tt = NUMBER;
            v = &t->array[at - 1];
        } else {
            const Node *q = &t->node[at - t->size - 1];
            a[3] = q->key;
            v = &q->val;
        }
        a[2] = a[3];
        if (n >= 2) a[4] = *v;
        for (int j = 2; j < n; j++) a[3 + j].tt = NIL;
        pc += JUMP(pc[1]) + 2;
        NEXT
    }
call: {
        // One script function calling another; the rest of a call is the original's.
        Value *f = A;
#ifdef ABSPACE_CHECKS
        if (watch.on && (f->tt != FUNCTION || f->v.f->is_c)) { watch.bad++; watch.on = false; }
#endif
        if (f->tt != FUNCTION || f->v.f->is_c) return pc;
        const Proto *p = f->v.f->u.p;
        int b = i >> 23;
        Value *top = b ? f + b : L->top;
        if (p->vararg || L->ci == L->end_ci || (char *) L->stack_last - (char *) top <= p->stack * 8) return pc;
        L->ci->savedpc = pc + 1;
        Value *first = f + 1, *most = first + p->params, *end = first + p->stack;
        if (top > most) top = most;
        for (; top < end; top++) top->tt = NIL;
        Call *c = ++L->ci;
        *c = (Call) { first, f, end, c->savedpc, (int) ((i >> 14) & 0x1ff) - 1, 0 };
        L->top = end;
        L->base = base = first;
        frame->cl = f->v.f;
        frame->k = p->k;
        frame->depth++;
        k = p->k;
        L->savedpc = pc = p->code;
        NEXT
    }
ret: {
        if (frame->depth == 1 || (L->open && L->open->v >= base)) return pc;
        Value *a = A;
        int b = i >> 23;
        Value *top = b ? a + b - 1 : L->top;
        Call *c = L->ci--;
        Value *to = c->func;
        int n = c->wanted;
        for (; n && a < top; n--) *to++ = *a++;
        for (; n > 0; n--) (to++)->tt = NIL;
        c--;
        L->top = c[1].wanted == -1 ? to : c->top;
        L->base = base = c->base;
        L->savedpc = pc = c->savedpc;
        frame->cl = c->func->v.f;
        frame->k = c->func->v.f->u.p->k;
        k = frame->k;
        frame->depth--;
        NEXT
    }
other:
    STORE_SEEN;
    return pc;
}

// In place of the head of the original's loop.  There r7 is the State, r6 the next
// instruction, r5 the base; it goes on with r8 the instruction and its address + 4 kept.
uint32_t lua_fast_to[2];                    // past the hook check; the hook check
__attribute__((naked)) static void loop_head(void) {
    __asm__("ldrb   r3, [r7, #56]\n"
        "cmp    r3, #0\n"
        "bne    1f\n"
        "mov    r0, r7\n"
        "mov    r1, r6\n"
        "mov    r2, r5\n"
        "mov    r3, sp\n"
        "bl     lua_fast_run\n"
        "mov    r6, r0\n"
        "ldr    r5, [r7, #12]\n"
        "ldr    r8, [r6]\n"
        "add    ip, r6, #4\n"
        "str    ip, [sp, #12]\n"
        "ldr    ip, =lua_fast_to\n"
        "ldr    pc, [ip]\n"
        "1:\n"
        "add    ip, r6, #4\n"
        "ldr    r8, [r6]\n"
        "str    ip, [sp, #12]\n"
        "tst    r3, #12\n"
        "ldr    r0, =lua_fast_to\n"
        "ldreq  pc, [r0]\n"
        "ldr    pc, [r0, #4]\n"
        ".ltorg\n");
}

// After every physics step the engine writes the place, angle and speed of each moving
// thing into its Lua table: a protected stack, a string made (or found again) from the
// name, a checked rawset(), several hundred instructions per number.  The field nearly
// always exists already, so it is looked for by the name's hash and written in place.
typedef struct { void *vtable; uint32_t other; State *L; } Wrapped;
typedef struct { uint32_t other[4]; Wrapped *state; int ref; } LuaTable;
AT(Wrapped, L, 8); AT(LuaTable, ref, 20);
static const Value *(*table_number)(const Table *t, int n);     // luaH_getnum()
static void (*push_string)(State *L, const char *s, uint32_t len);
static void (*raw_set)(State *L, int at);

static inline uint32_t hash_of(const char *s, uint32_t len) {   // as luaS_newlstr()
    uint32_t h = len;
    for (uint32_t i = len, step = (len >> 5) + 1; i >= step; i -= step) h ^= (h << 5) + (h >> 2) + (uint8_t) s[i - 1];
    return h;
}

static __attribute__((noinline)) void put(const LuaTable *to, const char *name, uint32_t len, uint32_t hash, Value value) {
    State *const L = to->state->L;
    const Table *const refs = *(Table **) ((uint8_t *) L->g + 92);
    const uint32_t at = (uint32_t) to->ref - 1;
    const Value *const o = at < (uint32_t) refs->size ? &refs->array[at] : table_number(refs, to->ref);
    if (o->tt == TABLE) {
        const Table *const t = o->v.t;
        for (Node *n = &t->node[hash & ((1u << t->lsize) - 1)]; n; n = n->next) {
            if (n->key.tt != STRING || n->key.v.s->hash != hash || n->key.v.s->len != len) continue;
            if (memcmp(n->key.v.s + 1, name, len)) continue;
#ifdef ABSPACE_CHECKS
            static unsigned puts, bad;
            Value *const top = L->top;
            push_string(L, name, len);
            if (get_string(t, L->top[-1].v.s) != &n->val) bad++;
            L->top = top;
            if (!(++puts % 50000)) l_info("PUTTEST fields %u bad %u", puts, bad);
#endif
            n->val = value;
            return;
        }
    }
    Value *const top = L->top;                                  // a new field: the long way
    *L->top++ = *o;
    push_string(L, name, len);
    *L->top++ = value;
    raw_set(L, -3);
    L->top = top;
}

static uint32_t hash_x, hash_y, hash_angle, hash_sleeping;
static inline Value number(uint32_t bits) { return (Value) { .v.raw = bits, .tt = NUMBER }; }
static void put_x(const LuaTable *t, const uint32_t *v) { put(t, "x", 1, hash_x, number(*v)); }
static void put_y(const LuaTable *t, const uint32_t *v) { put(t, "y", 1, hash_y, number(*v)); }
static void put_angle(const LuaTable *t, const uint32_t *v) { put(t, "angle", 5, hash_angle, number(*v)); }
static void put_named(const LuaTable *t, const char *name, const uint32_t *v) {
    const uint32_t len = strlen(name);
    put(t, name, len, hash_of(name, len), number(*v));
}
static void put_sleeping(const uint8_t *object) {
    const uint8_t *const body = *(const uint8_t *const *) (object + 92);
    put((const LuaTable *) (object + 36), "sleeping", 8, hash_sleeping,
        (Value) { .v.b = !(*(const uint16_t *) (body + 4) & 2), .tt = BOOLEAN });
}

// Every frame the scripts put the sensors of every pig where they are already.  For the
// engine that is a body moved, its shapes filed anew and two numbers written to a script's
// table by name.  When all of those hold these very values, nothing would change.
static void (*engine_set_position)(uint8_t *scene, const char **name, uint32_t x, uint32_t y);
static uint8_t *(*object_find)(uint8_t *map, const char **name);

static const Value *field_of(const LuaTable *of, const char *name, uint32_t len, uint32_t hash) {
    const Table *const refs = *(Table **) ((uint8_t *) of->state->L->g + 92);
    const uint32_t at = (uint32_t) of->ref - 1;
    const Value *const o = at < (uint32_t) refs->size ? &refs->array[at] : table_number(refs, of->ref);
    if (o->tt != TABLE) return &nil_value;
    for (const Node *n = &o->v.t->node[hash & ((1u << o->v.t->lsize) - 1)]; n; n = n->next)
        if (n->key.tt == STRING && n->key.v.s->hash == hash && n->key.v.s->len == len && !memcmp(n->key.v.s + 1, name, len)) return &n->val;
    return &nil_value;
}

static bool is_there(uint8_t *scene, const char **name, uint32_t x, uint32_t y) {
    uint8_t *const map = scene + 456, *const node = object_find(map, name);
    if (node == map + 4) return false;
    const uint32_t *const object = *(uint32_t **) (node + 20);
    const uint32_t *const body = (const uint32_t *) (uintptr_t) object[92 / 4];
    if (!body) return false;
    if (object[0] != x || object[1] != y || object[3] != x || object[4] != y || object[28] != x || object[29] != y) return false;
    // b2Body: place 3 4, own centre 7 8, centre before 9 10 and now 11 12, angle before 13 and now 14
    if (body[3] != x || body[4] != y || body[7] << 1 || body[8] << 1 || body[9] != x || body[10] != y || body[11] != x ||
        body[12] != y || body[13] != body[14]) return false;
    if (*(const int32_t *) ((uintptr_t) body[88 / 4] + 102400 + 472 + 40)) return false;     // other moves wait to be handled
    const LuaTable *const table = (const LuaTable *) ((const uint8_t *) object + 36);
    const Value *v = field_of(table, "x", 1, hash_x);
    if (v->tt != NUMBER || v->v.raw != x) return false;
    v = field_of(table, "y", 1, hash_y);
    return v->tt == NUMBER && v->v.raw == y;
}

static void set_position(uint8_t *scene, const char **name, uint32_t x, uint32_t y) {
    if (!is_there(scene, name, x, y)) {
        engine_set_position(scene, name, x, y);
        return;
    }
    if (step_busy()) {                              // the solver may just be moving it: look again then
        const uint32_t at[2] = { x, y };
        uint8_t *const body = *(uint8_t **) (*(uint8_t **) (object_find(scene + 456, name) + 20) + 92);
        step_place(body, (const float *) at, 0);
        return;
    }
#ifdef ABSPACE_CHECKS
    static unsigned same, bad;
    static uint32_t before[2][40];
    const uint32_t *const object = *(uint32_t **) (object_find(scene + 456, name) + 20), *const body = (uint32_t *) (uintptr_t) object[23];
    memcpy(before[0], object, 160); memcpy(before[1], body, 160);
    const State *const L = ((const LuaTable *) (object + 9))->state->L;
    const Value *v = &L->gt;                        // objects.world[name] is the object's own table?
    const char *const path[3] = { "objects", "world", *name };
    for (int i = 0; i < 3 && v->tt == TABLE; i++) {
        const uint32_t len = strlen(path[i]), hash = hash_of(path[i], len);
        const Node *n = &v->v.t->node[hash & ((1u << v->v.t->lsize) - 1)];
        while (n && !(n->key.tt == STRING && n->key.v.s->hash == hash && !strcmp((const char *) (n->key.v.s + 1), path[i]))) n = n->next;
        v = n ? &n->val : &nil_value;
    }
    const Value *mine = field_of((const LuaTable *) (object + 9), "x", 1, hash_x), *theirs = &nil_value;
    if (v->tt == TABLE)
        for (const Node *n = &v->v.t->node[hash_x & ((1u << v->v.t->lsize) - 1)]; n; n = n->next)
            if (n->key.tt == STRING && !strcmp((const char *) (n->key.v.s + 1), "x")) theirs = &n->val;
    engine_set_position(scene, name, x, y);
    if (mine != theirs || memcmp(before[0], object, 160) || memcmp(before[1], body, 160) || !is_there(scene, name, x, y)) bad++;
    if (!(++same % 2000)) l_info("PLACETEST calls %u bad %u", same, bad);
#endif
}

// setSpriteRotation(name, angle): the decorations that turn, every frame
static void (*engine_sprite_rotation)(uint8_t *scene, const char **name, float angle);
static const float *half_turn;
static void sprite_rotation(uint8_t *scene, const char **name, float angle) {
    static const char field[] = "spriteAngle";
    static uint32_t hash;
    uint8_t *const map = scene + 456, *const node = object_find(map, name);
    Value *v = NULL;
    if (node != map + 4) {
        if (!hash) hash = hash_of(field, sizeof(field) - 1);
        v = (Value *) field_of((const LuaTable *) (*(uint8_t **) (node + 20) + 36), field, sizeof(field) - 1, hash);
    }
    if (!v || v->tt != NUMBER) { engine_sprite_rotation(scene, name, angle); return; }
    const float turn = *half_turn + *half_turn;
    float at = fmodf(angle, turn);
    if (at < 0) at += turn;
    v->v.n = at;
    *(float *) (*(uint8_t **) (node + 20) + 128) = at;
#ifdef ABSPACE_CHECKS
    static unsigned calls, bad;
    const uint32_t mine = v->v.raw;
    v->v.raw = 0;
    engine_sprite_rotation(scene, name, angle);
    if (v->v.raw != mine || *(uint32_t *) (*(uint8_t **) (node + 20) + 128) != mine) bad++;
    if (!(++calls % 1000)) l_info("TURNTEST calls %u bad %u", calls, bad);
#endif
}

static void places_install(so_module *mod) {
    enum { SET_POSITION = 0x797c4, FIND = 0x6b6ec };
    static const uint32_t start[4] = { 0xe92d47f0, 0xe2809f72, 0xe24dd048, 0xe2804f73 };
    const uint32_t base = (uint32_t) mod->text_base;
    if (memcmp((void *) (base + SET_POSITION), start, sizeof(start)) || *(uint32_t *) (base + FIND) != 0xe92d47f0) {
        l_warn("lua_fast: unknown setPosition; keeping it");
        return;
    }
    uint32_t *old = (uint32_t *) so_alloc_code(mod, 16);
    if (!old) return;
    const uint32_t go_on[4] = { start[0], start[1], 0xe51ff004u, base + SET_POSITION + 8 };
    so_write(old, go_on, sizeof(go_on));
    engine_set_position = (void *) old;
    object_find = (void *) (base + FIND);
    const uint32_t jump[2] = { 0xe51ff004u, (uint32_t) (uintptr_t) set_position };
    so_write((void *) (base + SET_POSITION), jump, sizeof(jump));

    enum { SPRITE_ROTATION = 0x79f30 };         // begins with a load relative to its place
    const uint32_t *const code = (const uint32_t *) (base + SPRITE_ROTATION);
    static const uint32_t turn[4] = { 0xe92d41f0, 0xed2d8b02, 0xe79f3003, 0xedd37a00 };
    const uint32_t name_at = *(const uint32_t *) (base + 0x7a04c) + base + 0x79fcc;
    if (code[0] != 0xe59f310c || memcmp(code + 1, turn, sizeof(turn)) || memcmp((void *) name_at, "spriteAngle", 12) || !(old = (uint32_t *) so_alloc_code(mod, 20))) {
        l_warn("lua_fast: unknown setSpriteRotation; keeping it");
        return;
    }
    half_turn = *(const float **) (base + 0x79f44 + *(const uint32_t *) (base + 0x7a044));
    const uint32_t first[5] = { 0xe59f3008u, turn[0], 0xe51ff004u, base + SPRITE_ROTATION + 8, *(const uint32_t *) (base + 0x7a044) };
    so_write(old, first, sizeof(first));
    engine_sprite_rotation = (void *) old;
    const uint32_t to[2] = { 0xe51ff004u, (uint32_t) (uintptr_t) sprite_rotation };
    so_write((void *) (base + SPRITE_ROTATION), to, sizeof(to));
}

static void fields_install(so_module *mod) {
    enum { GETNUM = 0x3f3b00, PUSHLSTRING = 0x3fea3c, RAWSET = 0x3ff79c };
    static const struct { uint32_t at, code[4]; void *to; } set[5] = {
        { 0x5c5a4, { 0xe92d4070, 0xe24dd010, 0xe1a04000, 0xe1a06001 }, put_x },
        { 0x5b69c, { 0xe92d4070, 0xe24dd010, 0xe1a04000, 0xe1a06001 }, put_y },
        { 0x5b718, { 0xe92d4070, 0xe24dd010, 0xe1a04000, 0xe1a06001 }, put_angle },
        { 0x6ac68, { 0xe92d40f0, 0xe24dd014, 0xe1a04000, 0xe1a05001 }, put_named },
        { 0x6a8e4, { 0xe92d40f0, 0xe24dd014, 0xe1a04000, 0xe1a05001 }, put_named },
    };
    static const uint32_t sleeping[5] = { 0xe595305c, 0xe28dac01, 0xe5951034, 0xe1a0000a, 0xe1d3b0b4 };
    const uint32_t base = (uint32_t) mod->text_base;
    bool known = !memcmp((void *) (base + 0x95658), sleeping, sizeof(sleeping)) &&
                 *(uint32_t *) (base + 0x958d0) == 0xebff398d && *(uint32_t *) (base + 0x959f0) == 0xeb09a949;
    for (int i = 0; i < 5; i++) known &= !memcmp((void *) (base + set[i].at), set[i].code, 16);
    if (!known) { l_warn("lua_fast: unknown field code; keeping it"); return; }
    table_number = (void *) (base + GETNUM);
    push_string = (void *) (base + PUSHLSTRING);
    raw_set = (void *) (base + RAWSET);
    hash_x = hash_of("x", 1); hash_y = hash_of("y", 1); hash_angle = hash_of("angle", 5); hash_sleeping = hash_of("sleeping", 8);
    for (int i = 0; i < 5; i++) {
        const uint32_t jump[2] = { 0xe51ff004u, (uint32_t) (uintptr_t) set[i].to };
        so_write((void *) (base + set[i].at), jump, sizeof(jump));
    }
    // mov r0, r5; ldr ip, [pc, #4]; blx ip; b 956c0; its address
    const uint32_t call[5] = { 0xe1a00005u, 0xe59fc004u, 0xe12fff3cu, 0xea000015u, (uint32_t) (uintptr_t) put_sleeping };
    so_write((void *) (base + 0x95658), call, sizeof(call));
    // For each moving thing the engine also makes, and drops, a second handle to its
    // table that it never uses.
    static const uint32_t nop = 0xe1a00000u;
    so_write((void *) (base + 0x958d0), &nop, 4);
    so_write((void *) (base + 0x959f0), &nop, 4);
    places_install(mod);
}

// table.remove(list, at): the game's queue of events is a list that something is taken out
// of all the time, and the original moves up all that follows by two calls for each.
static int (*original_remove)(State *L), (*object_length)(State *L, int at);

static int table_remove(State *L) {
    const Value *const a = L->base;
    if (a >= L->top || a->tt != TABLE) return original_remove(L);
    Table *const t = a->v.t;
    const int n = object_length(L, 1);
    int at = n;
    if (a + 1 < L->top && a[1].tt != NIL) {
        if (a[1].tt != NUMBER || !(a[1].v.n >= 1.f && a[1].v.n < 1e6f) || (float) (int) a[1].v.n != a[1].v.n) return original_remove(L);
        at = (int) a[1].v.n;
    }
    if (n > t->size || at < 1 || at > n) return original_remove(L);
    const Value gone = t->array[at - 1];
#ifdef ABSPACE_CHECKS
    static unsigned calls, bad;
    static Value after[2048];
    if (n <= 2048) {
        memcpy(after, t->array, n * sizeof(Value));
        memmove(&after[at - 1], &after[at], (n - at) * sizeof(Value));
        after[n - 1].tt = NIL;
        const int r = original_remove(L);
        const Value *const top = &L->top[-1];
        bool same = r == 1 && top->tt == gone.tt && (gone.tt == NIL || top->v.raw == gone.v.raw);
        for (int i = 0; i < n; i++) same &= after[i].tt == t->array[i].tt && (after[i].tt == NIL || after[i].v.raw == t->array[i].v.raw);
        if (!same) bad++;
        if (!(++calls % 500)) l_info("REMOVETEST calls %u bad %u", calls, bad);
        return r;
    }
#endif
    memmove(&t->array[at - 1], &t->array[at], (n - at) * sizeof(Value));
    t->array[n - 1].tt = NIL;
    *L->top++ = gone;
    return 1;
}

static void remove_install(so_module *mod) {
    enum { REMOVE = 0x3f5840, OBJLEN = 0x3fe234 };
    static const uint32_t start[4] = { 0xe92d40f8, 0xe3a02005, 0xe1a06000, 0xe3a01001 };
    const uint32_t base = (uint32_t) mod->text_base;
    uint32_t *old;
    if (memcmp((void *) (base + REMOVE), start, sizeof(start)) || !(old = (uint32_t *) so_alloc_code(mod, 16))) {
        l_warn("lua_fast: unknown table.remove; keeping it");
        return;
    }
    const uint32_t go_on[4] = { start[0], start[1], 0xe51ff004u, base + REMOVE + 8 };
    so_write(old, go_on, sizeof(go_on));
    original_remove = (void *) old;
    object_length = (void *) (base + OBJLEN);
    const uint32_t jump[2] = { 0xe51ff004u, (uint32_t) (uintptr_t) table_remove };
    so_write((void *) (base + REMOVE), jump, sizeof(jump));
}

void lua_fast_install(so_module *mod) {
    enum { HEAD = 0x40172c, NEXT_C = 0x3f9604, IPAIRS_C = 0x3f9694 };
    static const uint32_t expect[6] = { 0xe5d73038, 0xe286c004, 0xe5968000, 0xe313000c, 0xe58dc00c, 0x0a000028 };
    const uint32_t base = (uint32_t) mod->text_base;
    if (mod->text_size < HEAD + 64 || memcmp((void *) (base + HEAD), expect, sizeof(expect)) ||
        *(uint32_t *) (base + NEXT_C) != 0xe92d4010 || *(uint32_t *) (base + NEXT_C + 4) != 0xe3a02005 ||
        *(uint32_t *) (base + IPAIRS_C) != 0xe92d4038 || *(uint32_t *) (base + IPAIRS_C + 4) != 0xe3a01002) {
        l_warn("lua_fast: unknown code; keeping it");
        return;
    }
    lua_next_c = base + NEXT_C;
    lua_ipairs_c = base + IPAIRS_C;
    lua_fast_to[0] = base + 0x4017e8;
    lua_fast_to[1] = base + 0x401740;
    const uint32_t jump[2] = { 0xe51ff004u, (uint32_t) (uintptr_t) loop_head };
    so_write((void *) (base + HEAD), jump, sizeof(jump));
    fields_install(mod);
    remove_install(mod);
    l_success("lua_fast: in front of the interpreter");
}
