// Every hit makes the game call particles.native_addParticlesWithMode(table) a few
// times, and each call asked Lua for 34 settings by name, one at a time, although 15
// of them (velocities, scales, angles...) are almost never in the table.  Here the
// table is read once, in place.  Whatever is unusual still goes the original way, so
// the particles come out the same.
#include "particles.h"
#include "utils/logger.h"
#include "utils/stats.h"

#include <kubridge.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

// Lua 5.1 as built into the game: lua_Number is float.
typedef struct { union { float n; const struct Table *t; const uint8_t *s; } v; int tt; } Value;
typedef struct { Value value, key; void *next; } Node;
typedef struct Table {
    void *gc;
    uint8_t tt, marked, flags, log_nodes;
    struct Table *metatable;
    Value *array;
    Node *node;
    Node *last_free;
    void *gclist;
    int array_size;
} Table;
typedef struct { void *gc; uint8_t info[4]; Value *top; } State;
enum { T_NIL = 0, T_NUMBER = 3, T_STRING = 4, T_TABLE = 5 };

typedef struct { void *vtable; void *a; State *L; } LuaState;            // the game's wrappers
typedef struct { void *vtable; void *a[3]; LuaState *state; int ref; } LuaTable;

typedef struct { float amount, x, y, w, h, angle, theme, mode, z; } Args;

static void (*get_ref)(State *, int index, int ref);                    // lua_rawgeti
int particles_overrides = 1;                                            // table changes the definition
uint32_t particles_resume[4];                                           // code addresses, see install
#ifdef ABSPACE_TOUCH_SCRIPT
int particles_check, particles_original;                                                 // for comparing the two
#endif

// The settings of one call, or NULL if the original code has to read them.
__attribute__((used)) const Args *particles_args(const LuaTable *table) {
    static Args a;
    particles_overrides = 1;
#ifdef ABSPACE_TOUCH_SCRIPT
    if (particles_original) return NULL;
#endif
    State *L = table->state->L;
    get_ref(L, -10000, table->ref);
    const Value v = *--L->top;
    if (v.tt != T_TABLE || v.v.t->metatable) return NULL;

    a.amount = a.z = 0.f;
    a.theme = -1.f;
    unsigned have = 0;
    int overrides = 0;
    const Node *n = v.v.t->node, *end = n + (1u << v.v.t->log_nodes);
    for (; n < end; n++) {
        if (n->key.tt != T_STRING || n->value.tt == T_NIL) continue;
        const uint32_t len = *(const uint32_t *) (n->key.v.s + 12);
        const char *k = (const char *) n->key.v.s + 16;
        float *to;
        unsigned bit = 0;
#define IS(name) (len == sizeof(name) - 1 && !memcmp(k, name, sizeof(name) - 1))
        if (len == 1) switch (*k) {
            case 'x': to = &a.x; bit = 1; break;
            case 'y': to = &a.y; bit = 2; break;
            case 'w': to = &a.w; bit = 4; break;
            case 'h': to = &a.h; bit = 8; break;
            case 'z': to = &a.z; break;
            default: continue;
        }
        else if (IS("angle")) { to = &a.angle; bit = 16; }
        else if (IS("mode")) { to = &a.mode; bit = 32; }
        else if (IS("amount")) to = &a.amount;
        else if (IS("themeLayerIndex")) to = &a.theme;
        else {
            // min... and max... of anything, gravityX, gravityY, lifeTime
            if (len >= 6 && (!memcmp(k, "min", 3) || !memcmp(k, "max", 3) || !memcmp(k, "gravity", 6) || !memcmp(k, "lifeTi", 6)))
                overrides = 1;
            continue;
        }
#undef IS
        if (n->value.tt != T_NUMBER) return NULL;
        *to = n->value.v.n;
        have |= bit;
    }
    if (have != 63) return NULL;
    particles_overrides = overrides;
    return &a;
}

// Replaces two instructions after the definition's name has been read.
__attribute__((naked, target("arm"))) static void read_args(void) {
    __asm__ volatile(
        "add r0, sp, #1024\n"
        "bl particles_args\n"
        "cmp r0, #0\n"
        "ldr ip, =particles_resume\n"
        "beq 1f\n"
        "vldr s21, [r0]\n"
        "vldr s25, [r0, #4]\n"
        "vldr s22, [r0, #8]\n"
        "vldr s23, [r0, #12]\n"
        "vldr s24, [r0, #16]\n"
        "vldr s20, [r0, #20]\n"
        "vldr s30, [r0, #24]\n"
        "vldr s16, [r0, #28]\n"
        "ldr r1, [r0, #32]\n"
        "str r1, [sp, #44]\n"
        "add r1, sp, #312\n"
        "str r1, [sp, #20]\n"
        "ldr pc, [ip]\n"
        "1: mov r0, r5\n"
        "ldr r1, [sp, #1040]\n"
        "ldr pc, [ip, #4]\n"
        ".ltorg\n");
}

// Replaces two instructions before the definition's settings are looked for in the table.
__attribute__((naked, target("arm"))) static void apply_overrides(void) {
    __asm__ volatile(
        "ldr r4, [r0]\n"
        "ldr r1, =particles_overrides\n"
        "ldr ip, =particles_resume\n"
        "ldr r1, [r1]\n"
        "vcmp.f32 s21, #0.0\n"
        "cmp r1, #0\n"
        "ldreq pc, [ip, #8]\n"
        "ldr pc, [ip, #12]\n"
        ".ltorg\n");
}

#ifdef ABSPACE_CHECKS
// Test builds: runs each call both ways from the same random state and compares.
typedef struct { uint8_t pad[36]; uint8_t *begin, *end, *cap; } Particles;
static int (*original)(Particles *, LuaTable *);
static uint8_t *rng;
static int measured(Particles *p, LuaTable *t) {
    enum { SIZE = 84, RNG = 4096 * 4 + 8, MAX = 200 };
    static uint8_t saved[RNG], first[MAX * SIZE];
    static unsigned calls, wrong;
    if (particles_check) {
        const size_t used = p->end - p->begin;
        memcpy(saved, rng, RNG);
        particles_original = 1;
        original(p, t);
        size_t made = p->end - p->begin - used;
        if (made > sizeof(first)) made = sizeof(first);
        memcpy(first, p->begin + used, made);
        p->end = p->begin + used;                       // leaks a few names, harmless here
        memcpy(rng, saved, RNG);
        particles_original = 0;
        original(p, t);
        const size_t made2 = p->end - p->begin - used;
        calls++;
        // Words 0 and 1 are std::string (compared by text), 81-83 are padding.
        static unsigned at[21], count;
        bool same = made == sizeof(first) || made2 == made;
        for (size_t i = 0; i + SIZE <= made && i + SIZE <= made2; i += SIZE) {
            uint32_t a[21], b[21];
            memcpy(a, first + i, SIZE);
            memcpy(b, p->begin + used + i, SIZE);
            a[20] &= 255; b[20] &= 255;
            count++;
            for (int w = 0; w < 21; w++)
                if (w < 2 ? strcmp((char *) a[w], (char *) b[w]) != 0 : a[w] != b[w]) { at[w]++; same = false; }
        }
        if (!same) wrong++;
        if (!(calls % 100)) {
            char line[200];
            int n = 0;
            line[0] = 0;
            for (int w = 0; w < 21; w++) if (at[w]) n += snprintf(line + n, sizeof(line) - n, " word%d=%u", w, at[w]);
            l_info("PARTICLES %u calls compared, %u particles, %u differ%s", calls, count, wrong, line);
        }
        return 0;
    }
    const unsigned start = STAT_NOW();
    const uint8_t *before = p->end;
    original(p, t);
    STAT(part_us, STAT_NOW() - start);
    STAT(part_calls, 1);
    if (p->end > before && (p->end - before) < 100000) STAT(part_made, (p->end - before) / SIZE);
    return 0;
}
#endif

void particles_install(so_module *mod) {
    // Offsets in the supported .so; the code there is checked before use.
    enum { READ = 0x51ce4, READ_DONE = 0x52138, APPLY = 0x52270, APPLY_DONE = 0x52b9c, RAWGETI = 0x3ff078 };
    static const uint32_t code_read[3] = { 0xe1a00005, 0xe59d1410, 0xeb0ac228 };
    static const uint32_t code_apply[4] = { 0xeef5aa40, 0xe5904000, 0xeef1fa10, 0x1a00001c };
    const uint32_t base = (uint32_t) mod->text_base;
    if (mod->text_size < RAWGETI + 64 || memcmp((void *) (base + READ), code_read, sizeof(code_read)) ||
        memcmp((void *) (base + APPLY), code_apply, sizeof(code_apply)) ||
        *(uint32_t *) (base + READ_DONE) != 0xe598a038 || *(uint32_t *) (base + APPLY_DONE) != 0xe5981028 ||
        *(uint32_t *) (base + RAWGETI) != 0xe2513000) {
        l_warn("particles: unknown code; keeping it");
        return;
    }
    get_ref = (void *) (base + RAWGETI);
    particles_resume[0] = base + READ_DONE;
    particles_resume[1] = base + READ + 8;
    particles_resume[2] = base + APPLY_DONE;
    particles_resume[3] = base + APPLY + 8;
    const uint32_t jump1[2] = { 0xe51ff004u, (uint32_t) (uintptr_t) read_args };
    const uint32_t jump2[2] = { 0xe51ff004u, (uint32_t) (uintptr_t) apply_overrides };
    so_write((void *) (base + READ), jump1, sizeof(jump1));
    so_write((void *) (base + APPLY), jump2, sizeof(jump2));
    // Every particle looks its picture up by name twice, first to see whether it is
    // there; the first answer (r0) will do.  Same for the composite kind.
    static const struct { uint32_t at, code[2], branch; } twice[2] = {
        { 0x52e58, { 0xe598001c, 0xe1a01009 }, 0xea000003 },            // b 52e6c
        { 0x530c8, { 0xe598001c, 0xe1a01009 }, 0xea000001 },            // b 530d4
    };
    for (int i = 0; i < 2; i++) {
        uint32_t *p = (uint32_t *) (base + twice[i].at);
        if (!memcmp(p, twice[i].code, 8)) so_write(p, &twice[i].branch, 4);
        else l_warn("particles: unknown code at %x", twice[i].at);
    }
#ifdef ABSPACE_CHECKS
    uint32_t *slot = (uint32_t *) (base + 0x6f43e8 + 44);
    if (*slot == base + 0x51c1c) {
        original = (void *) *slot;
        rng = (uint8_t *) (base + 0x3a3a98 + 0x35eb34);
        const uint32_t to = (uint32_t) (uintptr_t) measured;
        so_write(slot, &to, sizeof(to));
    } else l_warn("particles: no slot to measure (%x)", *slot);
#endif
    l_success("particles: settings are read natively");
}
