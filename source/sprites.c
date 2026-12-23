// The way of a sprite from its name to the six vertices added to the current batch, which
// the engine goes some eighty times per frame: look the name up (three times: width, height,
// drawing), place it, turn it into a quad, compare the batch's state, copy the vertices.
// Same arithmetic in the same order, so the vertices are the same to the last bit; test
// builds let the original do the work and compare.
#include "draw.h"
#include "lookup.h"
#include "physics.h"
#include "reimpl/compat_extra.h"
#include "utils/logger.h"
#include "utils/stats.h"

#include <so_util/so_util.h>
#include <string.h>

#define AT(p, off, type) (*(__typeof__(type) *) ((uint8_t *) (p) + (off)))

typedef struct { float x, y, z; } Vertex;
typedef struct { float u, v; } Point;
typedef void (*Quad)(void *image, void *gfx, float x, float y, float w, float h, const Point *uv, void *material, const void *colors);
typedef void (*Sprite)(uint8_t *sprite, void *gfx, float x, float y, int v, int h, void *material, const void *colors);
typedef void (*Append)(uint8_t *batch, int kind, void *material, const Vertex *v, const Point *uv, const void *colors, void *image);
typedef void (*Compo)(uint8_t *compo, void *gfx, float x, float y, int v, int h);
typedef void (*Named)(uint8_t *res, const uint8_t **name, float x, float y, int v, int h);
typedef int (*Size)(uint8_t *res, const uint8_t **name);

float cosf_soloader(float x), sinf_soloader(float x);         // reimpl/fast_sincos.c

static Quad quad_original;
static Append append;
static Compo compo;
static void *(*material_solid)(void *gfx), *(*material_alpha)(void *gfx);
static int (*has_alpha)(const int *format);
static uint32_t quad_at;

#ifdef ABSPACE_CHECKS
static Sprite sprite_original;
static Named named_original;
static struct { bool on; void *image; float x, y, w, h; const Point *uv; } want_quad;
static struct { bool on; uint8_t *sprite; float x, y; int v, h; } want_sprite;
static struct { bool on; const uint8_t *what; float x, y; int v, h; } want_named;
static unsigned quads, bad_quads, places, bad_places;
#endif

// False: nothing of it is on the screen.
static bool corners(Vertex *v, void *gfx, const uint8_t *st, float x, float y, float w, float h) {
    if (st[76]) {
        const float r = x + w, b = y + h;
        v[0] = (Vertex) { x, y, 0.f }; v[1] = (Vertex) { r, y, 0.f };
        v[2] = (Vertex) { x, b, 0.f }; v[3] = (Vertex) { r, b, 0.f };
        return true;
    }
    static const uint32_t depth = 0x3a83126fu;
    float z;
    memcpy(&z, &depth, 4);
    const int *const rect = AT(AT(gfx, 0, uint8_t *), 100, const int *(*)(void *))(gfx);
    const float *const m = (const float *) (st + 16);       // the matrix, then x, y, their scales, the pivot
    const float turn = AT(st, 72, const float);
    if (turn == 0.f) {
        x += m[4]; y += m[5];
        const float kx = (m[6] + m[6]) / (float) (rect[2] - rect[0]), ky = m[7] * -2.f / (float) (rect[3] - rect[1]);
        const float r = x + w, b = y + h;
        const float x0 = x * kx - 1.f, x1 = r * kx - 1.f, y0 = 1.f + ky * y, y1 = 1.f + b * ky;
        if (w * m[6] < 0.f) { if (x0 < -1.f || x1 >= 1.f) return false; }
        else if (x1 < -1.f || x0 >= 1.f) return false;
        if (h * m[7] < 0.f) { if (y0 > 1.f || y1 <= -1.f) return false; }
        else if (y1 > 1.f || y0 <= -1.f) return false;
        v[0] = (Vertex) { x0, y0, z }; v[1] = (Vertex) { x1, y0, z };
        v[2] = (Vertex) { x0, y1, z }; v[3] = (Vertex) { x1, y1, z };
        return true;
    }
    const float px = m[8], py = m[9];
    x = x + px + m[4]; y = y + py + m[5];
    const float kx = (m[6] + m[6]) / (float) (rect[2] - rect[0]), ky = m[7] * -2.f / (float) (rect[3] - rect[1]);
    const float lx = x + -px * m[0], ly = y + -px * m[1], tx = -py * m[2], ty = -py * m[3];
    w -= px; h -= py;
    const float rx = x + w * m[0], ry = y + w * m[1], bx = h * m[2], by = h * m[3];
    const float x0 = (lx + tx) * kx - 1.f, y0 = 1.f + (ly + ty) * ky, x1 = (tx + rx) * kx - 1.f, y1 = 1.f + (ty + ry) * ky;
    const float x2 = (lx + bx) * kx - 1.f, y2 = 1.f + (ly + by) * ky, x3 = (rx + bx) * kx - 1.f, y3 = 1.f + (ry + by) * ky;
    if (x0 < -1.f && x1 < -1.f && x2 < -1.f && x3 < -1.f) return false;
    if (y0 < -1.f && y1 < -1.f && y2 < -1.f && y3 < -1.f) return false;
    if (x0 >= 1.f && x1 >= 1.f && x2 >= 1.f && x3 >= 1.f) return false;
    if (y0 >= 1.f && y1 >= 1.f && y2 >= 1.f && y3 >= 1.f) return false;
    v[0] = (Vertex) { x0, y0, z }; v[1] = (Vertex) { x1, y1, z };
    v[2] = (Vertex) { x2, y2, z }; v[3] = (Vertex) { x3, y3, z };
    return true;
}

static void quad(uint8_t *image, void *unused, float x, float y, float w, float h, const Point *uv, void *material, const void *colors) {
    (void) unused;
    uint8_t *const gfx = AT(image, 12, uint8_t *);
    const uint8_t *const st = AT(AT(gfx, 0, uint8_t *), 96, const uint8_t *(*)(void *))(gfx);
    Vertex v[4];
#ifdef ABSPACE_CHECKS
    if (want_quad.on) {
        want_quad.on = false; places++;
        if (image != want_quad.image || x != want_quad.x || y != want_quad.y || w != want_quad.w || h != want_quad.h || uv != want_quad.uv) bad_places++;
    }
    const bool seen = corners(v, gfx, st, x, y, w, h);
    uint8_t *const b = AT(gfx, 52, uint8_t *);
    const int before = AT(gfx, 28, int);
    quad_original(image, unused, x, y, w, h, uv, material, colors);
    bool same = seen == (AT(gfx, 28, int) != before);
    if (seen && same) {
        const uint8_t *const at = AT(b, 184, uint8_t *) - 72, *const uvs = AT(b, 196, uint8_t *) - 48;
        static const uint8_t order[6] = { 0, 1, 2, 2, 1, 3 };
        for (int i = 0; i < 6; i++) same &= !memcmp(at + i * 12, &v[order[i]], 12) && !memcmp(uvs + i * 8, &uv[order[i]], 8);
    }
    if (!same) bad_quads++;
    if (!(++quads % 5000)) l_info("QUADTEST quads %u bad %u, places %u bad %u", quads, bad_quads, places, bad_places);
    return;
#else
    if (!corners(v, gfx, st, x, y, w, h)) return;
    if (!material) {
        uint8_t *const format = AT(image, 16, uint8_t *);
        const int f = AT(AT(format, 0, uint8_t *), 28, int (*)(void *))(format);
        material = has_alpha(&f) || AT(st, 64, const float) < 1.f ? material_alpha(gfx) : material_solid(gfx);
    }
    uint8_t *const b = AT(gfx, 52, uint8_t *);
    uint8_t *const at = AT(b, 184, uint8_t *), *const uvs = AT(b, 196, uint8_t *);
    if (colors || at == AT(b, 180, uint8_t *) || AT(b, 172, void *) != image || AT(b, 176, void *) != material || AT(b, 164, int) != 2 ||
        AT(b, 8, uint32_t) != AT(st, 0, const uint32_t) || AT(b, 12, uint32_t) != AT(st, 4, const uint32_t) ||
        AT(b, 16, uint32_t) != AT(st, 8, const uint32_t) || AT(b, 20, uint32_t) != AT(st, 12, const uint32_t) || AT(b, 72, float) != AT(st, 64, const float) || AT(b, 204, void *) != AT(b, 208, void *) ||
        AT(b, 188, uint8_t *) - at < 72 || AT(b, 200, uint8_t *) - uvs < 48 || AT(b, 168, uint8_t *) != gfx) {
        append(b, 2, material, v, uv, colors, image);
        return;
    }
    AT(gfx, 28, int)++;
    Vertex *const o = (Vertex *) at;
    o[0] = v[0]; o[1] = v[1]; o[2] = v[2]; o[3] = v[2]; o[4] = v[1]; o[5] = v[3];
    Point *const p = (Point *) uvs;
    p[0] = uv[0]; p[1] = uv[1]; p[2] = uv[2]; p[3] = uv[2]; p[4] = uv[1]; p[5] = uv[3];
    AT(b, 184, uint8_t *) = at + 72;
    AT(b, 196, uint8_t *) = uvs + 48;
#endif
}

static void sprite_draw(uint8_t *s, void *gfx, float x, float y, int v, int h, void *material, const void *colors) {
#ifdef ABSPACE_CHECKS
    if (want_sprite.on) {
        want_sprite.on = false; places++;
        if (s != want_sprite.sprite || x != want_sprite.x || y != want_sprite.y || v != want_sprite.v || h != want_sprite.h) bad_places++;
    }
    const float x_in = x, y_in = y;
#endif
    const int wide = AT(s, 20, int16_t), high = AT(s, 22, int16_t);
    if (v == 3 || v == 4) y -= (float) (int) (AT(s, 28, float) + 0.5f);
    else if (v == 1) y -= (float) (high >> 1);
    else if (v == 2) y -= (float) high;
    if (h == 3) x -= (float) (int) (AT(s, 24, float) + 0.5f);
    else if (h == 2) x -= (float) wide;
    else if (h == 1) x -= (float) (wide >> 1);
    uint8_t *const image = AT(AT(s, 8, uint8_t *), 12, uint8_t *);
    const uint32_t draw = AT(AT(image, 0, uint8_t *), 24, uint32_t);
#ifdef ABSPACE_CHECKS
    if (draw == quad_at) {
        want_quad.on = true; want_quad.image = image; want_quad.x = x; want_quad.y = y;
        want_quad.w = (float) wide; want_quad.h = (float) high; want_quad.uv = (const Point *) (s + 32);
    }
    sprite_original(s, gfx, x_in, y_in, v, h, material, colors);
    want_quad.on = false;
    return;
#endif
    if (draw == quad_at) quad(image, gfx, x, y, (float) wide, (float) high, (const Point *) (s + 32), material, colors);
    else ((Quad) (uintptr_t) draw)(image, gfx, x, y, (float) wide, (float) high, (const Point *) (s + 32), material, colors);
}

// What a name stands for: { kind, ?, object }, the last of a list; kind 1 is a sprite, 2 is
// put together from several.  Scripts and engine ask for width, height and drawing in turn.
typedef struct Node { uint32_t color; struct Node *parent, *left, *right; const uint8_t *key; uint8_t *list, *end; } Node;

static inline const uint8_t *last_of(const Node *n) {
    return !n || n->end == n->list || n->end == (uint8_t *) 12 ? NULL : n->end - 12;
}

static const uint8_t *named(uint8_t *res, const uint8_t **name) {
    Node *const root = AT(res, 1240, Node *);
    return root ? last_of(tree_get(root, *name)) : NULL;
}

static inline void draw_what(uint8_t *res, const uint8_t *what, float x, float y, int v, int h) {
    if (!what) return;
    uint8_t *const object = AT(what, 8, uint8_t *const);
    if (AT(what, 0, const int) == 1) sprite_draw(object, AT(res, 12, void *), x, y, v, h, NULL, NULL);
    else if (AT(what, 0, const int) == 2) compo(object, AT(res, 12, void *), x, y, v, h);
}

// Noted for the drawing thread (draw.c): what, x, y, v, h; res; and where the drawing state is to be
static void run_what(const uint32_t *a) {
    float x, y;
    memcpy(&x, a + 1, 4); memcpy(&y, a + 2, 4);
    draw_what((uint8_t *) (uintptr_t) a[5], (const uint8_t *) (uintptr_t) a[0], x, y, (int) a[3], (int) a[4]);
}
static void run_placed(const uint32_t *a) {
    uint8_t *const gfx = AT((uintptr_t) a[5], 12, uint8_t *);
    uint8_t *const st = AT(AT(gfx, 0, uint8_t *), 96, uint8_t *(*)(void *))(gfx);
    memcpy(st + 16, a + 7, 40);
    memcpy(st + 72, a + 6, 4);
    run_what(a);
}
static uint32_t *note_what(uint8_t *res, const uint8_t *what, float x, float y, int v, int h, const uint8_t *st) {
    uint32_t *const a = draw_note(st ? run_placed : run_what, st ? 17 : 6);
    a[0] = (uint32_t) (uintptr_t) what;
    memcpy(a + 1, &x, 4); memcpy(a + 2, &y, 4);
    a[3] = v; a[4] = h; a[5] = (uint32_t) (uintptr_t) res;
    if (st) { memcpy(a + 6, st + 72, 4); memcpy(a + 7, st + 16, 40); }
    draw_noted(false);
    return a;
}

static void draw_name(uint8_t *res, const uint8_t **name, const uint8_t *what, float x, float y, int v, int h) {
    if (draw_capture && guest_on_main_thread()) { note_what(res, what, x, y, v, h, draw_capture); return; }
#ifdef ABSPACE_CHECKS
    if (want_named.on) {
        want_named.on = false; places++;
        if (what != want_named.what || x != want_named.x || y != want_named.y || v != want_named.v || h != want_named.h) bad_places++;
    }
    if (what && AT(what, 0, const int) == 1) {
        want_sprite.on = true; want_sprite.sprite = AT(what, 8, uint8_t *const); want_sprite.x = x; want_sprite.y = y;
        want_sprite.v = v; want_sprite.h = h;
    }
    named_original(res, name, x, y, v, h);
    if (want_sprite.on) { want_sprite.on = false; bad_places++; }
    return;
#endif
    draw_what(res, what, x, y, v, h);
}

static void named_draw(uint8_t *res, const uint8_t **name, float x, float y, int v, int h) { draw_name(res, name, named(res, name), x, y, v, h); }

static int size_of(const uint8_t *what, int sprite_at, int compo_at) {
    if (!what) return 0;
    const uint8_t *const object = AT(what, 8, uint8_t *const);
    if (AT(what, 0, const int) == 1) return (int) (AT(object, sprite_at, const float) + 0.5f);
    return AT(what, 0, const int) == 2 ? AT(object, compo_at, const int) : 0;
}
static int named_pivot_x(uint8_t *res, const uint8_t **name) { return size_of(named(res, name), 24, 52); }
static int named_pivot_y(uint8_t *res, const uint8_t **name) { return size_of(named(res, name), 28, 56); }

// For the background's layers, whose names stay in their places
static const uint8_t *named_placed(uint8_t *res, const uint8_t **name) {
    Node *const root = AT(res, 1240, Node *);
    return root ? last_of(tree_get_placed(root, name)) : NULL;
}

// A layer's pieces, each a sprite with a place, a speed and a scale of its own
typedef struct {
    const uint8_t *sprite; uint32_t a[4]; bool still; uint8_t b[15]; float c, d, from, x, to, scale_x, scale_y, turn; uint32_t e[2];
    const uint8_t *name; float going, turning; uint8_t f[12];
} Piece;
_Static_assert(sizeof(Piece) == 100 && __builtin_offsetof(Piece, still) == 20 && __builtin_offsetof(Piece, from) == 44 && __builtin_offsetof(Piece, turn) == 64 &&
               __builtin_offsetof(Piece, name) == 76 && __builtin_offsetof(Piece, turning) == 84, "Piece");
#ifdef ABSPACE_CHECKS
enum { PIECES = 256 };
static struct { const uint8_t **name; float x, y; uint32_t st[15]; float piece_x, piece_to; } want_piece[PIECES];
static int want_pieces, want_next;
static unsigned pieces_seen, bad_pieces;
static void check_piece(const uint8_t **name, float x, float y, int v, int h, const uint8_t *st) {
    if (want_next >= want_pieces) return;
    __typeof__(&want_piece[0]) const w = &want_piece[want_next++];
    const Piece *const p = (const Piece *) ((const uint8_t *) name - 76);
    if (w->name != name || memcmp(&w->x, &x, 4) || memcmp(&w->y, &y, 4) || v != 4 || h != 3 || memcmp(w->st, st + 16, 60) || memcmp(&w->piece_x, &p->x, 8)) bad_pieces++;
    if (!(++pieces_seen % 500)) l_info("PIECETEST pieces %u bad %u", pieces_seen, bad_pieces);
}
#endif

// s: what the engine has in s17 to s27 at this point.  False: it is to do it itself.
bool drawn_pieces(uint8_t *scene, uint8_t *layer, uint8_t *st, const float *s) {
    Piece *p = AT(layer, 88, Piece *), *const end = AT(layer, 92, Piece *);
    uint8_t *const gfx = AT(scene, 124, uint8_t *), *const res = AT(scene, 132, uint8_t *);
    typedef uint32_t (*Extent)(void *);
    const uint32_t wide = AT(AT(gfx, 0, uint8_t *), 108, Extent)(gfx), high = AT(AT(gfx, 0, uint8_t *), 112, Extent)(gfx);
    const float s17 = s[0], s19 = s[2], s20 = s[3], s22 = s[5], s23 = s[6], s24 = s[7], s25 = s[8], s26 = s[9], s27 = s[10];
    const float world = AT(scene, 728, const float), room = s24 * s23 + AT(scene, 340, const float) * s23;
    const float edge = room / world, other = -room / world, far = (float) high / world, base = AT(layer, 56, const float);
    const float at_x = (s22 - s25 * AT(layer, 68, const float)) * s19, a = AT(layer, 48, const float) * AT(scene, 324, const float);
    const float at_y = (a + a + s27 - s26 * AT(layer, 72, const float)) * s19;
    const bool large = wide >= 1024 && high >= 600;
    float sine = 0.f, cosine = 1.f, known = 0.f;
#ifdef ABSPACE_CHECKS
    want_pieces = want_next = 0;
    if (end - p > PIECES) return false;
    uint32_t before[15];
    memcpy(before, st + 16, 60);
#endif
    for (; p < end; p++) {
        __builtin_prefetch((uint8_t *) (p + 1) + 32);
        __builtin_prefetch((uint8_t *) (p + 1) + 76);
        float x = p->x, to = p->to;
        if (!p->still) {
            if (x > edge) { if (p->going > 0.f) x = x - edge; }
            else if (x < other) { if (p->going < 0.f) x = x + edge; }
            float way = p->from - to;
            if (way < 0.f) way = -way;
            if (far < way) to = p->turning > 0.f ? p->from - s23 : p->from + s23;
#ifndef ABSPACE_CHECKS
            p->x = x; p->to = to;
#endif
        }
        const float turn = base + p->turn;
        if (memcmp(&turn, &known, 4)) { cosine = cosf_soloader(turn); sine = sinf_soloader(turn); known = turn; }
        float kx = s20 * p->scale_x, ky = s20 * p->scale_y, sx, sy;
        if (large) { sx = kx = kx + s17; sy = ky = ky + s17; }
        else { sx = sy = kx + s17 * s24; kx = s17 + kx; ky = s17 + ky; }
        float *const o = (float *) (st + 16);       // the matrix, x, y, their scales, the pivot, what is left alone, the turn
        o[0] = cosine; o[1] = sine; o[2] = -sine; o[3] = cosine;
        o[4] = at_x / kx; o[5] = at_y / ky; o[6] = sx; o[7] = sy;
        o[8] = (float) (int) (AT(p->sprite, 24, const float) + 0.5f);
        o[9] = (float) (int) (AT(p->sprite, 28, const float) + 0.5f);
        o[14] = turn;
        const float px = world * x / kx, py = world * to / ky;
#ifdef ABSPACE_CHECKS
        __typeof__(&want_piece[0]) const w = &want_piece[want_pieces++];
        w->name = &p->name; w->x = px; w->y = py; w->piece_x = x; w->piece_to = to;
        memcpy(w->st, o, 60);
#else
        draw_what(res, named_placed(res, &p->name), px, py, 4, 3);
#endif
    }
#ifdef ABSPACE_CHECKS
    (void) res;
    memcpy(st + 16, before, 60);
    return false;
#endif
    return true;
}

void placed_draw(uint8_t *res, const uint8_t **name, float x, float y, int v, int h) {
#ifdef ABSPACE_CHECKS
    uint8_t *const gfx = AT(res, 12, uint8_t *);
    if (want_next < want_pieces) check_piece(name, x, y, v, h, AT(AT(gfx, 0, uint8_t *), 96, const uint8_t *(*)(void *))(gfx));
#endif
    draw_name(res, name, named_placed(res, name), x, y, v, h); }
int placed_pivot_x(uint8_t *res, const uint8_t **name) { return size_of(named_placed(res, name), 24, 52); }
int placed_pivot_y(uint8_t *res, const uint8_t **name) { return size_of(named_placed(res, name), 28, 56); }
bool sprites_native;

// ---- The scripts' own drawSprite([sheet,] name, x, y [, align, align]) and getSpritePivot([sheet,] name)
typedef struct { union { float n; uint32_t raw; const uint8_t *s; } v; int tt; } Value;
enum { NUMBER = 3, STRING = 4 };
static int (*script_draw_original)(uint8_t *self, uint8_t *state), (*script_pivot_original)(uint8_t *self, uint8_t *state);
static void (*alignment)(int *vh, const char *name);

static const uint8_t *named_text(uint8_t *res, const Value *name) {
    Node *const root = AT(res, 1240, Node *);
    return root ? last_of(tree_get_text(root, (const char *) name->v.s + 16, AT(name->v.s, 12, const uint32_t))) : NULL;
}

static int script_draw_plainly(uint8_t *self, uint8_t *state) { if (draw_open) draw_sync(); return script_draw_original(self, state); }

// With a width and a height, too
enum { SIZED = 0x287194 };
static void (*sized)(uint8_t *res, const uint8_t *const *name, uint32_t x, uint32_t y, uint32_t w, uint32_t high, int v, int h);
static void run_sized(const uint32_t *a) {
    const uint8_t *const name = (const uint8_t *) (uintptr_t) a[0];
    sized((uint8_t *) (uintptr_t) a[7], &name, a[1], a[2], a[3], a[4], (int) a[5], (int) a[6]);
}

static int script_draw(uint8_t *self, uint8_t *state) {
    uint8_t *const L = AT(state, 8, uint8_t *);
    const Value *a = AT(L, 12, const Value *);
    int n = AT(L, 8, const Value *) - a;
    if (n > 3 && a[1].tt == STRING) {
        const uint8_t *const t = a[1].v.s + 16, c = t[0] | 32;   // may be a number as a string (inf, nan too): not for us
        if ((c < 'a' && t[0]) || c > 'z' || (c == 'i' && (t[1] | 32) == 'n' && (t[2] | 32) == 'f') || (c == 'n' && (t[1] | 32) == 'a' && (t[2] | 32) == 'n'))
            return script_draw_plainly(self, state);
        a++; n--;
    }
    if (n < 3 || a[0].tt != STRING || a[1].tt != NUMBER || a[2].tt != NUMBER || (n > 3 && a[3].tt != STRING) || (n > 4 && a[4].tt != STRING))
        return script_draw_plainly(self, state);
    int vh[2] = { 4, 3 };
    if (n > 3) alignment(vh, (const char *) a[3].v.s + 16);
    if (n > 4) alignment(vh, (const char *) a[4].v.s + 16);
    uint8_t *const res = self + 24;
    bool later = draw_open;
#ifdef ABSPACE_CHECKS
    static unsigned turn;
    if (later && !(++turn & 7)) { draw_sync(); later = false; }     // some go the way that is compared
#endif
    if (n > 6) {                                    // the sixth alone is ignored
        if (!later || a[5].tt != NUMBER || a[6].tt != NUMBER) return script_draw_plainly(self, state);
        Node *const root = AT(res, 1240, Node *);
        const Node *const node = root ? tree_get_text(root, (const char *) a[0].v.s + 16, AT(a[0].v.s, 12, const uint32_t)) : NULL;
        if (!node) return 0;                        // nothing of that name
        uint32_t *const c = draw_note(run_sized, 8);
        c[0] = (uint32_t) (uintptr_t) node->key;    // a std::string of the engine's
        c[1] = a[1].v.raw; c[2] = a[2].v.raw; c[3] = a[5].v.raw; c[4] = a[6].v.raw;
        c[5] = vh[0]; c[6] = vh[1]; c[7] = (uint32_t) (uintptr_t) res;
        draw_noted(false);
        return 0;
    }
    const uint8_t *const what = named_text(res, a);
    if (later) { note_what(res, what, a[1].v.n, a[2].v.n, vh[0], vh[1], NULL); return 0; }
#ifdef ABSPACE_CHECKS
    want_named.on = true; want_named.what = what; want_named.x = a[1].v.n; want_named.y = a[2].v.n; want_named.v = vh[0]; want_named.h = vh[1];
    script_draw_original(self, state);
    if (want_named.on) { want_named.on = false; bad_places++; }
#else
    draw_what(res, what, a[1].v.n, a[2].v.n, vh[0], vh[1]);
#endif
    return 0;
}

static int script_pivot(uint8_t *self, uint8_t *state) {
    uint8_t *const L = AT(state, 8, uint8_t *);
    const Value *const a = AT(L, 12, const Value *) + (AT(L, 8, uint8_t *) - AT(L, 12, uint8_t *) == 8 ? 0 : 1);
    Value *const top = AT(L, 8, Value *);
    if (a >= top || a->tt != STRING) return script_pivot_original(self, state);
    const uint8_t *const what = named_text(self + 24, a);
    const Value x = { .v.n = (float) size_of(what, 24, 52), .tt = NUMBER }, y = { .v.n = (float) size_of(what, 28, 56), .tt = NUMBER };
#ifdef ABSPACE_CHECKS
    const int r = script_pivot_original(self, state);
    const Value *const t = AT(L, 8, const Value *);
    places++;
    if (r != 2 || t[-2].v.raw != x.v.raw || t[-1].v.raw != y.v.raw) bad_places++;
    return r;
#endif
    top[0] = x;
    top[1] = y;
    AT(L, 8, Value *) = top + 2;
    return 2;
}

void sprites_install(so_module *mod) {
    enum { QUAD = 0x2cbedc, SPRITE = 0x2a1928, NAMED = 0x287078, PIVOT_X = 0x2881e4, PIVOT_Y = 0x2882b0, SCRIPT_DRAW = 0x2a4038, SCRIPT_PIVOT = 0x2a2fe8, APPEND = 0x2f1fb0,
           COMPO = 0x282f4c, ALIGN = 0x282b38, SOLID = 0x2cb600, ALPHA = 0x2cb7a4, HAS_ALPHA = 0x327b0c };
    const uint32_t base = (uint32_t) mod->text_base;
    static const struct { uint32_t at, code[2]; } known[] = {
        { QUAD,    { 0xe92d4070, 0xed2d8b0c } }, { SPRITE,  { 0xe92d40f0, 0xed2d8b02 } }, { NAMED, { 0xe92d4ff0, 0xe24dd01c } },
        { SCRIPT_DRAW, { 0xe92d47f0, 0xe1a04001 } }, { SCRIPT_PIVOT, { 0xe92d41f0, 0xe1a06000 } },
        { PIVOT_X, { 0xe92d47f0, 0xe2809e4d } }, { PIVOT_Y, { 0xe92d47f0, 0xe2809e4d } },
    };
    for (unsigned i = 0; i < sizeof(known) / sizeof(*known); i++)
        if (memcmp((void *) (base + known[i].at), known[i].code, 8)) {
            l_warn("sprites: unknown code at %x (%08x %08x); keeping the original", (unsigned) known[i].at,
                   (unsigned) *(uint32_t *) (base + known[i].at), (unsigned) *(uint32_t *) (base + known[i].at + 4));
            return;
        }
    append = (Append) (base + APPEND);
    compo = (Compo) (base + COMPO);
    material_solid = (void *) (base + SOLID);
    material_alpha = (void *) (base + ALPHA);
    has_alpha = (void *) (base + HAS_ALPHA);
    quad_at = base + QUAD;
    void *old[5];
    for (int i = 0; i < 5; i++) {
        uint32_t *const o = (uint32_t *) so_alloc_code(mod, 16);
        if (!o) return;
        const uint32_t go_on[4] = { known[i].code[0], known[i].code[1], 0xe51ff004u, base + known[i].at + 8 };
        so_write(o, go_on, sizeof(go_on));
        old[i] = o;
    }
    quad_original = (Quad) old[0];
    script_draw_original = (void *) old[3];
    script_pivot_original = (void *) old[4];
    alignment = (void *) (base + ALIGN);
    sized = (void *) (base + SIZED);
#ifdef ABSPACE_CHECKS
    sprite_original = (Sprite) old[1];
    named_original = (Named) old[2];
#endif
    void *const to[] = { quad, sprite_draw, named_draw, script_draw, script_pivot, named_pivot_x, named_pivot_y };
    for (unsigned i = 0; i < sizeof(known) / sizeof(*known); i++) {
        const uint32_t jump[2] = { 0xe51ff004u, (uint32_t) (uintptr_t) to[i] };
        so_write((void *) (base + known[i].at), jump, sizeof(jump));
    }
    sprites_native = true;
    l_success("sprites: native path installed");
}
