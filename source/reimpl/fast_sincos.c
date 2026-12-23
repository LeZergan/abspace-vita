// Built without -ffast-math: reordering would undo the two-step range reduction.
#include "reimpl/fast_sincos.h"
#include "reimpl/compat_extra.h"
#include "utils/stats.h"

// The game asks for the sine and cosine of the same angle one after the other, and for
// the angles of things at rest again every frame.  The main thread and the drawing one remember both.
#define SC_BITS 9
typedef struct { uint32_t key; float sin, cos; } SinCos;        // key: inverted bits of the angle
static SinCos sc_known[2][1 << SC_BITS];

static inline const SinCos *sc_get(int who, float x) {
    uint32_t v;
    memcpy(&v, &x, 4);
    // Most often it is upright, or the same as just now (the other one of the two, the next tile)
    static const SinCos upright = { ~0u, 0.f, 1.f };
    static SinCos last[2] __attribute__((aligned(32)));
    if (!v) return &upright;
    if (last[who].key == ~v) return &last[who];
    SinCos *e = &sc_known[who][(v * 0x9e3779b1u) >> (32 - SC_BITS)];
    STAT(trig, 1);
    if (e->key != ~v) {
        STAT(trig_new, 1);
        e->key = ~v;
        fast_sincosf(x, &e->sin, &e->cos);
    }
    last[who] = *e;
    return e;
}

float sinf_soloader(float x) {
    const int who = guest_thread();
    return who >= 0 ? sc_get(who, x)->sin : fast_sinf(x);
}

float cosf_soloader(float x) {
    const int who = guest_thread();
    return who >= 0 ? sc_get(who, x)->cos : fast_cosf(x);
}

#define AT_BITS 8
static struct { uint32_t y, x; float v; } at_known[2][1 << AT_BITS];

float atan2f_soloader(float y, float x) {
    const int who = guest_thread();
    if (who < 0) return atan2f(y, x);
    uint32_t a, b;
    memcpy(&a, &y, 4);
    memcpy(&b, &x, 4);
    const unsigned i = ((a * 0x9e3779b1u) ^ (b * 0x85ebca6bu)) >> (32 - AT_BITS);
    STAT(atan, 1);
    if (at_known[who][i].y != ~a || at_known[who][i].x != ~b) {
        STAT(atan_new, 1);
        at_known[who][i].y = ~a;
        at_known[who][i].x = ~b;
        at_known[who][i].v = atan2f(y, x);
    }
    return at_known[who][i].v;
}
