#include "vita/i18n.h"
#include "vita/i18n_data.h"         // generated from source/vita/lang/ by the build

#include <arm_neon.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#define FONT_DIR "data/fonts/1024x768/"
#define TEXTS    "data/localization/TEXTS_BASIC.dat"

enum { RUSSIAN = 8 };               // SCE_SYSTEM_PARAM_LANG_RUSSIAN

static const I18nLanguage *active;

bool i18n_init(int console_language) {
    active = NULL;
    for (unsigned i = 0; i < sizeof(i18n_languages) / sizeof(*i18n_languages); i++)
        if (i18n_languages[i].console == console_language) active = &i18n_languages[i];
    return active != NULL;
}

static unsigned be16(const uint8_t *p) { return p[0] << 8 | p[1]; }
static unsigned be32(const uint8_t *p) { return (unsigned) p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static unsigned le32(const uint8_t *p) { return (unsigned) p[3] << 24 | p[2] << 16 | p[1] << 8 | p[0]; }
static void put16(uint8_t *p, unsigned v) { p[0] = v >> 8; p[1] = v; }
static void put32(uint8_t *p, unsigned v) { put16(p, v >> 16); put16(p + 2, v); }
static void put32le(uint8_t *p, unsigned v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

//---------------------------------------------------------------------- pictures

typedef struct { int w, h; uint8_t *px; } Image;    // RGBA, premultiplied

static bool image_new(Image *im, int w, int h) {
    im->w = w;
    im->h = h;
    im->px = (w > 0 && h > 0 && w <= 2048 && h <= 2048) ? calloc((size_t) w * h, 4) : NULL;
    return im->px != NULL;
}

static void premultiply(Image *im) {
    for (uint8_t *p = im->px, *e = p + im->w * im->h * 4; p < e; p += 4)
        for (int c = 0; c < 3; c++) p[c] = p[c] * p[3] / 255;
}

// The game's 16-bit RGBA4444 textures (PVR version 2 header)
static bool load_pvr(Image *im, const uint8_t *d, unsigned n) {
    if (n < 52 || le32(d) != 52 || (le32(d + 16) & 0xff) != 0x10) return false;
    int h = le32(d + 4), w = le32(d + 8);
    if (!image_new(im, w, h)) return false;
    if (52 + (unsigned) w * h * 2 > n) { free(im->px); return false; }
    for (int i = 0; i < w * h; i++) {
        unsigned v = d[52 + i * 2] | d[53 + i * 2] << 8;
        for (int c = 0; c < 4; c++) im->px[i * 4 + c] = (v >> (12 - 4 * c) & 15) * 17;
    }
    premultiply(im);
    return true;
}

// Plain 8-bit RGBA PNG, which is all the game uses for fonts
static bool load_png(Image *im, const uint8_t *d, unsigned n) {
    if (n < 33 || memcmp(d, "\x89PNG", 4) != 0 || d[24] != 8 || d[25] != 6 || d[28] != 0) return false;
    if (!image_new(im, be32(d + 16), be32(d + 20))) return false;
    unsigned stride = im->w * 4, z = 0;
    uLongf size = (uLongf) (stride + 1) * im->h;
    uint8_t *packed = malloc(n), *raw = malloc(size);
    bool ok = packed && raw;
    for (unsigned o = 8; ok && o + 12 <= n; ) {
        unsigned len = be32(d + o);
        if (len > n - o - 12) { ok = false; break; }
        if (memcmp(d + o + 4, "IDAT", 4) == 0) { memcpy(packed + z, d + o + 8, len); z += len; }
        o += len + 12;
    }
    ok = ok && uncompress(raw, &size, packed, z) == Z_OK && size == (uLongf) (stride + 1) * im->h;
    for (int y = 0; ok && y < im->h; y++) {
        const uint8_t *s = raw + y * (stride + 1);
        uint8_t *o = im->px + y * stride;
        for (unsigned x = 0; x < stride; x++) {
            int a = x >= 4 ? o[x - 4] : 0, b = y ? o[(int) x - (int) stride] : 0;
            int c = x >= 4 && y ? o[(int) x - (int) stride - 4] : 0, add = 0;
            int pa = abs(b - c), pb = abs(a - c), pc = abs(a + b - 2 * c);
            switch (s[0]) {
                case 1: add = a; break;
                case 2: add = b; break;
                case 3: add = (a + b) / 2; break;
                case 4: add = pa <= pb && pa <= pc ? a : pb <= pc ? b : c; break;
            }
            o[x] = s[x + 1] + add;
        }
    }
    free(packed);
    free(raw);
    if (!ok) { free(im->px); return false; }
    premultiply(im);
    return true;
}

static uint8_t *save_pvr(const Image *im, unsigned *size) {
    unsigned body = im->w * im->h * 2;
    uint8_t *d = calloc(1, 52 + body);
    if (!d) return NULL;
    static const unsigned masks[4] = { 0xf000, 0x0f00, 0x00f0, 0x000f };
    put32le(d, 52);
    put32le(d + 4, im->h);
    put32le(d + 8, im->w);
    put32le(d + 16, 0x8010);
    put32le(d + 20, body);
    put32le(d + 24, 16);
    for (int i = 0; i < 4; i++) put32le(d + 28 + i * 4, masks[i]);
    memcpy(d + 44, "PVR!", 4);
    put32le(d + 48, 1);
    for (int i = 0; i < im->w * im->h; i++) {
        const uint8_t *p = im->px + i * 4;
        unsigned v = 0;
        for (int c = 0; c < 4; c++) {
            unsigned k = c == 3 ? p[3] : p[3] ? p[c] * 255u / p[3] : 0;
            v = v << 4 | (k > 255 ? 15 : (k * 15 + 127) / 255);
        }
        d[52 + i * 2] = v;
        d[53 + i * 2] = v >> 8;
    }
    *size = 52 + body;
    return d;
}

//---------------------------------------------------------------------- letters

typedef struct { int x, y, w, h, top; } Glyph;      // top: height above the baseline

enum { ABOVE, BELOW, OGONEK, STROKE, JOIN, TURN };

// letter = base + mark; the small capitals follow from the lower case base
static const struct { uint16_t upper, lower; char base, mark; uint8_t how; } recipes[] = {
    { 0xC0, 0xE0, 'A', '`', ABOVE },  { 0xC1, 0xE1, 'A', '\'', ABOVE }, { 0xC2, 0xE2, 'A', '^', ABOVE },
    { 0xC3, 0xE3, 'A', '~', ABOVE },  { 0xC4, 0xE4, 'A', ':', ABOVE },  { 0xC8, 0xE8, 'E', '`', ABOVE },
    { 0xC9, 0xE9, 'E', '\'', ABOVE }, { 0xCA, 0xEA, 'E', '^', ABOVE },  { 0xCB, 0xEB, 'E', ':', ABOVE },
    { 0xCC, 0xEC, 'I', '`', ABOVE },  { 0xCD, 0xED, 'I', '\'', ABOVE }, { 0xCE, 0xEE, 'I', '^', ABOVE },
    { 0xCF, 0xEF, 'I', ':', ABOVE },  { 0xD2, 0xF2, 'O', '`', ABOVE },  { 0xD3, 0xF3, 'O', '\'', ABOVE },
    { 0xD4, 0xF4, 'O', '^', ABOVE },  { 0xD5, 0xF5, 'O', '~', ABOVE },  { 0xD6, 0xF6, 'O', ':', ABOVE },
    { 0xD9, 0xF9, 'U', '`', ABOVE },  { 0xDA, 0xFA, 'U', '\'', ABOVE }, { 0xDB, 0xFB, 'U', '^', ABOVE },
    { 0xDC, 0xFC, 'U', ':', ABOVE },  { 0xD1, 0xF1, 'N', '~', ABOVE },  { 0xC7, 0xE7, 'C', ',', BELOW },
    { 0x106, 0x107, 'C', '\'', ABOVE }, { 0x143, 0x144, 'N', '\'', ABOVE }, { 0x15A, 0x15B, 'S', '\'', ABOVE },
    { 0x179, 0x17A, 'Z', '\'', ABOVE }, { 0x17B, 0x17C, 'Z', '.', ABOVE },
    { 0x104, 0x105, 'A', ',', OGONEK }, { 0x118, 0x119, 'E', ',', OGONEK },
    { 0x141, 0x142, 'L', '/', STROKE }, { 0x152, 0x153, 'O', 'E', JOIN }, { 0x1E9E, 0xDF, 'S', 'S', JOIN },
    { 0xBF, 0, '?', 0, TURN },
    { 0x401, 0x451, 'E', ':', ABOVE },                  // Cyrillic, used with the table below
};

// Draws part of `src`, scaled into a box of `dst`.  Taking the maximum merges both
// the letters' faces and their outlines, so the pieces look drawn as one.
// Weights are 7 bit; pixels outside the letter count as empty.
static void blend(Image *dst, float dx, float dy, float dw, float dh, const Image *src, Glyph g, bool mirror, bool flip) {
    enum { WIDEST = 256 };
    struct { int16_t at; uint8_t w; } col[WIDEST];
    int x0 = (int) dx, x1 = x0;
    if (x0 < 0) x0 = x1 = 0;
    for (; x1 < dx + dw && x1 < dst->w && x1 - x0 < WIDEST; x1++) {
        float u = (x1 + 0.5f - dx) * g.w / dw - 0.5f;
        if (mirror) u = g.w - 1 - u;
        int iu = (int) (u + 1) - 1;
        col[x1 - x0].at = iu;
        col[x1 - x0].w = (uint8_t) ((u - iu) * 128 + 0.5f);
    }
    for (int y = (int) dy; y < dy + dh && y < dst->h; y++) {
        if (y < 0) continue;
        float v = (y + 0.5f - dy) * g.h / dh - 0.5f;
        if (flip) v = g.h - 1 - v;
        int iv = (int) (v + 1) - 1, fv = (int) ((v - iv) * 128 + 0.5f);
        const uint32_t *r0 = iv >= 0 && iv < g.h ? (const uint32_t *) src->px + (g.y + iv) * src->w + g.x : NULL;
        const uint32_t *r1 = iv + 1 >= 0 && iv + 1 < g.h ? (const uint32_t *) src->px + (g.y + iv + 1) * src->w + g.x : NULL;
        uint32_t *o = (uint32_t *) dst->px + y * dst->w + x0;
        for (int i = 0; i < x1 - x0; i++, o++) {
            int l = col[i].at, r = l + 1;
            bool lin = l >= 0 && l < g.w, rin = r >= 0 && r < g.w;
            uint32_t p[4] = { r0 && lin ? r0[l] : 0, r0 && rin ? r0[r] : 0,
                              r1 && lin ? r1[l] : 0, r1 && rin ? r1[r] : 0 };
            if (!(p[0] | p[1] | p[2] | p[3])) continue;
            uint8x8_t fu = vdup_n_u8(col[i].w), nu = vdup_n_u8(128 - col[i].w);
            uint16x8_t top = vmlal_u8(vmull_u8(vcreate_u8(p[0]), nu), vcreate_u8(p[1]), fu);
            uint16x8_t low = vmlal_u8(vmull_u8(vcreate_u8(p[2]), nu), vcreate_u8(p[3]), fu);
            uint32x4_t sum = vmlal_n_u16(vmull_n_u16(vget_low_u16(top), 128 - fv), vget_low_u16(low), fv);
            uint8x8_t c = vqmovn_u16(vcombine_u16(vrshrn_n_u32(sum, 14), vdup_n_u16(0)));
            *o = vget_lane_u32(vreinterpret_u32_u8(vmax_u8(c, vcreate_u8(*o))), 0);
        }
    }
}

typedef struct {
    const uint8_t *records;
    int count;
    bool bare;                      // no thick outline, so marks need a real gap
} Font;

static bool find(const Font *f, unsigned code, Glyph *g) {
    for (int i = 0; i < f->count; i++) {
        const uint8_t *r = f->records + i * 12;
        if (be16(r) != code) continue;
        *g = (Glyph) { be16(r + 2), be16(r + 4), be16(r + 6), be16(r + 8), (int16_t) be16(r + 10) };
        return g->w > 0 && g->h > 0;
    }
    return false;
}

// Builds one letter on a cleared canvas; returns its box there.
static bool compose(const Font *f, const Image *sheet, int r, bool lower, Image *cell, Glyph *out) {
    Glyph b, m = { 0 }, plain, dotted;
    int to_lower = lower ? 'a' - 'A' : 0;
    bool letter = recipes[r].base != '?';
    if (!find(f, recipes[r].base + (letter ? to_lower : 0), &b)) return false;
    int rise = 4;                          // the game's own Ä and ä say how far marks stick out
    bool umlaut = find(f, lower ? 'a' : 'A', &plain) && find(f, lower ? 0xE4 : 0xC4, &dotted);
    if (umlaut) rise = dotted.top - plain.top;
    memset(cell->px, 0, (size_t) cell->w * cell->h * 4);
    float w = b.w, h = b.h;

    switch (recipes[r].how) {
        case ABOVE: {
            if (recipes[r].mark == ':') {  // cut the dots off that Ä
                if (!umlaut) return false;
                m = dotted;
                m.h = (int) (dotted.h * 0.27f);
            } else if (!find(f, recipes[r].mark, &m)) {
                return false;
            }
            float mh = h * 0.36f < m.h ? h * 0.36f : m.h;
            float mw = recipes[r].mark == '\'' ? m.w * 1.15f : m.w;
            if (mw > w + 4) mw = w + 4;
            float full = h + rise, body = full - mh * (f->bare ? 0.92f : 0.62f);
            if (mw > w) w = mw;
            *out = (Glyph) { 0, 0, (int) (w + 0.99f), (int) full, b.top + rise };
            blend(cell, (w - b.w) / 2, full - body, b.w, body, sheet, b, false, false);
            blend(cell, (w - mw) / 2, 0, mw, mh, sheet, m, false, false);
            return true;
        }
        case BELOW:
        case OGONEK: {
            if (!find(f, recipes[r].mark, &m)) return false;
            float mh = h * 0.36f, mw = m.w * mh / m.h * 1.1f, body = h - mh * 0.45f + 2;
            *out = (Glyph) { 0, 0, b.w, (int) h + 2, b.top };
            blend(cell, 0, 0, w, body, sheet, b, false, false);
            blend(cell, recipes[r].how == BELOW ? (w - mw) / 2 : w - mw, h + 2 - mh, mw, mh, sheet, m,
                  recipes[r].how == OGONEK, false);
            return true;
        }
        case STROKE:
            if (!find(f, recipes[r].mark, &m)) return false;
            *out = (Glyph) { 0, 0, b.w + 3, b.h, b.top };
            blend(cell, 3, 0, w, h, sheet, b, false, false);
            blend(cell, 0, h * 0.26f, w * 0.95f, h * 0.44f, sheet, m, false, false);
            return true;
        case JOIN: {
            if (!find(f, recipes[r].mark + to_lower, &m)) return false;
            float lap = recipes[r].base == 'O' ? w * 0.36f : w * 0.2f;
            float over = b.top > m.top ? b.top : m.top;
            *out = (Glyph) { 0, 0, (int) (w - lap + m.w), (int) (over - b.top + h) + 1, (int) over };
            blend(cell, 0, over - b.top, w, h, sheet, b, false, false);
            blend(cell, (int) (w - lap), over - m.top, m.w, m.h, sheet, m, false, false);
            return true;
        }
        case TURN:
            *out = (Glyph) { 0, 0, b.w, b.h, b.top };
            blend(cell, 0, 0, w, h, sheet, b, true, true);
            return true;
    }
    return false;
}

// Cyrillic, put together from pieces of the Latin letters.  All numbers are percent
// of the letter's box, which is as high as an "H" and `width` percent of its width.
enum { PIECES = 5 };
enum { MIRROR = 1, FLIP = 2, RIGHT = 4, CENTER = 8 };   // RIGHT, CENTER: what x means

typedef struct {
    char from;                      // capital; its small capital is used for lower case
    uint8_t flags, cut0, cut1;      // rows of the piece to use
    int8_t x, y;
    uint8_t w, h;                   // w 0: as wide as the original
} Piece;

static const struct { uint16_t upper; uint8_t width; Piece pieces[PIECES]; } cyrillic[] = {
    { 0x411,  92, { { 'P', FLIP, 0, 100, 0, 0, 100, 100 }, { 'L', FLIP, 76, 100, 0, 0, 96, 24 } } },
    { 0x413,  85, { { 'L', FLIP, 0, 100, 0, 0, 100, 100 } } },
    { 0x414, 122, { { 'V', FLIP, 0, 100, 10, 0, 80, 86 }, { 'L', 0, 72, 100, 2, 66, 96, 26 },
                    { 'I', 0, 70, 100, 0, 76, 0, 34 }, { 'I', RIGHT, 70, 100, 100, 76, 0, 34 } } },
    { 0x416, 150, { { 'K', MIRROR, 0, 100, 0, 0, 59, 100 }, { 'K', RIGHT, 0, 100, 100, 0, 59, 100 } } },
    { 0x417,  90, { { '3', 0, 0, 100, 0, 0, 100, 100 } } },
    { 0x418, 105, { { 'N', MIRROR, 0, 100, 0, 0, 100, 100 } } },
    { 0x419, 105, { { 'N', MIRROR, 0, 100, 0, 6, 100, 94 }, { 'O', CENTER, 66, 100, 50, -20, 56, 25 } } },
    { 0x41B, 105, { { 'V', FLIP, 0, 100, 0, 0, 100, 100 } } },
    { 0x41F, 105, { { 'I', 0, 0, 100, 0, 0, 0, 100 }, { 'I', RIGHT, 0, 100, 100, 0, 0, 100 }, { 'L', FLIP, 76, 100, 0, 0, 97, 24 } } },
    { 0x424, 138, { { 'O', 0, 0, 100, 0, 12, 100, 72 }, { 'I', CENTER, 0, 100, 50, -4, 0, 108 } } },
    { 0x426, 112, { { 'I', 0, 0, 100, 0, 0, 0, 100 }, { 'I', RIGHT, 0, 100, 94, 0, 0, 100 }, { 'L', 0, 76, 100, 0, 76, 94, 24 },
                    { 'I', RIGHT, 70, 100, 100, 84, 0, 30 } } },
    { 0x427, 100, { { 'U', 0, 0, 100, 0, 0, 98, 62 }, { 'I', RIGHT, 0, 100, 100, 0, 0, 100 } } },
    { 0x428, 166, { { 'I', 0, 0, 100, 0, 0, 0, 100 }, { 'I', CENTER, 0, 100, 50, 0, 0, 100 }, { 'I', RIGHT, 0, 100, 100, 0, 0, 100 },
                    { 'L', 0, 76, 100, 0, 76, 97, 24 } } },
    { 0x429, 172, { { 'I', 0, 0, 100, 0, 0, 0, 100 }, { 'I', CENTER, 0, 100, 48, 0, 0, 100 }, { 'I', RIGHT, 0, 100, 96, 0, 0, 100 },
                    { 'L', 0, 76, 100, 0, 76, 94, 24 }, { 'I', RIGHT, 70, 100, 100, 84, 0, 30 } } },
    { 0x42A, 115, { { 'L', FLIP | MIRROR, 0, 100, 0, 0, 48, 100 }, { 'P', FLIP | RIGHT, 0, 100, 100, 0, 78, 100 } } },
    { 0x42B, 135, { { 'P', FLIP, 0, 100, 0, 0, 68, 100 }, { 'I', RIGHT, 0, 100, 100, 0, 0, 100 } } },
    { 0x42C,  90, { { 'P', FLIP, 0, 100, 0, 0, 100, 100 } } },
    { 0x42D,  92, { { 'C', MIRROR, 0, 100, 0, 0, 100, 100 }, { '-', 0, 0, 100, 24, 40, 60, 22 } } },
    { 0x42E, 145, { { 'I', 0, 0, 100, 0, 0, 0, 100 }, { '-', 0, 0, 100, 14, 40, 36, 22 },
                    { 'O', RIGHT, 0, 100, 100, 0, 68, 100 } } },
    { 0x42F, 100, { { 'R', MIRROR, 0, 100, 0, 0, 100, 100 } } },
};
// These look like Latin letters and share their pictures
static const struct { uint16_t code; char same; } twins[] = {
    { 0x410, 'A' }, { 0x412, 'B' }, { 0x415, 'E' }, { 0x41A, 'K' }, { 0x41C, 'M' }, { 0x41D, 'H' },
    { 0x41E, 'O' }, { 0x420, 'P' }, { 0x421, 'C' }, { 0x422, 'T' }, { 0x423, 'Y' }, { 0x425, 'X' },
};
enum { TWINS = 2 * sizeof(twins) / sizeof(*twins), CYRILLIC = 2 * sizeof(cyrillic) / sizeof(*cyrillic) };

// The headline font is shaded from top to bottom and has light edges.  Turned pieces
// break that, so shade the finished letter again with the colours of the "H".
static void shade(const Image *sheet, Glyph h, Image *cell, Glyph g, int over) {
    uint8_t colour[96][3], face[96 * 128];
    int left = h.x + h.w / 5;                              // the middle of its left stem
    for (int y = 0; y < 96; y++) {
        int row = y - over, first = h.h / 8, last = h.h - h.h / 6;
        row = row < first ? first : row > last ? last : row;
        const uint8_t *p = sheet->px + ((h.y + row) * sheet->w + left) * 4;
        for (int c = 0; c < 3; c++) colour[y][c] = p[3] ? p[c] * 255 / p[3] : 0;
    }
    const uint8_t *light = colour[0], *dark = colour[95];
    int full = dark[0] > dark[1] ? dark[0] : dark[1];
    if (full < 1) return;
    for (int y = 0; y < g.h; y++)
        for (int x = 0; x < g.w; x++) {
            const uint8_t *p = cell->px + (y * cell->w + x) * 4;
            int v = (p[0] > p[1] ? p[0] : p[1]) * 255 / full;
            face[y * 128 + x] = v > 255 ? 255 : v;
        }
#define FACE(x, y) ((x) < 0 || (y) < 0 || (x) >= g.w || (y) >= g.h ? 0 : face[(y) * 128 + (x)])
    for (int y = 0; y < g.h; y++)
        for (int x = 0; x < g.w; x++) {
            uint8_t *p = cell->px + (y * cell->w + x) * 4;
            int f = FACE(x, y), near = FACE(x - 1, y), shadow = FACE(x - 1, y - 1) / 2;
            if (FACE(x + 1, y) < near) near = FACE(x + 1, y);
            if (FACE(x, y + 1) < near) near = FACE(x, y + 1);
            int edge = (255 - near) * 6 / 10;
            for (int c = 0; c < 3; c++)
                p[c] = (colour[y][c] * (255 - edge) + light[c] * edge) / 255 * f / 255;
            p[3] = f > shadow ? f : shadow;
        }
#undef FACE
}

static bool compose_cyrillic(const Font *f, const Image *sheet, int r, bool lower, Image *cell, Glyph *out) {
    Glyph h;
    int to_lower = lower ? 'a' - 'A' : 0;
    if (!find(f, 'H' + to_lower, &h)) return false;
    memset(cell->px, 0, (size_t) cell->w * cell->h * 4);
    float w = h.w * cyrillic[r].width / 100.0f, over = 0, end = h.h;
    for (int i = 0; i < PIECES && cyrillic[r].pieces[i].from; i++) {
        const Piece *p = &cyrillic[r].pieces[i];
        float top = p->y * h.h / 100.0f, bottom = (p->y + p->h) * h.h / 100.0f;
        if (-top > over) over = -top;
        if (bottom > end) end = bottom;
    }
    over = (int) (over + 0.99f);
    for (int i = 0; i < PIECES && cyrillic[r].pieces[i].from; i++) {
        const Piece *p = &cyrillic[r].pieces[i];
        Glyph g;
        if (!find(f, p->from + (p->from >= 'A' ? to_lower : 0), &g)) return false;
        float pw = p->w ? p->w * w / 100.0f : g.w, x = p->x * w / 100.0f;
        if (p->flags & RIGHT) x -= pw;
        if (p->flags & CENTER) x -= pw / 2;
        int cut = g.h * p->cut0 / 100;
        g.h = g.h * p->cut1 / 100 - cut;
        g.y += cut;
        blend(cell, x, over + p->y * h.h / 100.0f, pw, p->h * h.h / 100.0f, sheet, g,
              p->flags & MIRROR, p->flags & FLIP);
    }
    *out = (Glyph) { 0, 0, (int) (w + 0.99f), (int) (over + end + 0.99f), h.top + (int) over };
    if (out->w > cell->w || out->h > cell->h) return false;
    if (f->bare) shade(sheet, h, cell, *out, (int) over);
    return true;
}

// A font's table and picture are made together but asked for one by one, in any order
// and with other fonts in between, as the preloader's threads do.
typedef struct { void *data; unsigned size; } Made;
static const char *const fonts[] = { "FONT_SPACE_BASIC", "FONT_SPACE_BASIC_SMALL",
                                     "FONT_SPACE_BIG_HEADLINE", "FONT_SPACE_SCORE_TEXT" };
static struct { Made table, picture; } made[4];

// .dat: "KA3D" size "FONT" size, version, picture name, height, tracking, count, records
static uint8_t *extend_font(const char *name, unsigned *size, i18n_read read, Made *picture) {
    unsigned n = 0, pn = 0;
    uint8_t *d = read(name, &n), *result = NULL, *p = NULL;
    Image sheet = { 0 }, big = { 0 }, cell = { 0 };
    if (!d || n < 26 || memcmp(d, "KA3D", 4) != 0 || memcmp(d + 8, "FONT", 4) != 0) goto done;
    unsigned len = be16(d + 18), head = 20 + len;
    char path[128];
    if (len < 5 || len > 60 || head + 6 > n) goto done;
    snprintf(path, sizeof(path), FONT_DIR "%.*s", (int) len, (const char *) d + 20);
    Font f = { d + head + 6, be16(d + head + 4), (int16_t) be16(d + head + 2) >= 0 };
    if (head + 6 + f.count * 12u > n) goto done;
    p = read(path, &pn);
    if (!p || !(load_png(&sheet, p, pn) || load_pvr(&sheet, p, pn))) goto done;
    for (int i = 0; i < f.count; i++) {
        Glyph g;
        if (find(&f, be16(f.records + i * 12), &g) && (g.x + g.w > sheet.w || g.y + g.h > sheet.h)) goto done;
    }

    enum { LATIN = 2 * sizeof(recipes) / sizeof(*recipes), MOST = LATIN + CYRILLIC };
    bool russian = active->console == RUSSIAN;
    if (!image_new(&cell, 128, 96) || !image_new(&big, sheet.w, sheet.h + 520)) goto done;
    memcpy(big.px, sheet.px, (size_t) sheet.w * sheet.h * 4);
    result = malloc(n + (MOST + TWINS + 1) * 12);
    if (!result) goto done;
    memcpy(result, d, n);
    uint8_t *rec = result + head + 6 + f.count * 12;
    int x = 2, y = sheet.h + 2, row = 0, count = f.count;
    for (int i = 0; i < MOST; i++) {
        int c = i - LATIN;
        unsigned code = c >= 0 ? cyrillic[c / 2].upper + (c & 1) * 0x20u : i & 1 ? recipes[i / 2].lower : recipes[i / 2].upper;
        Glyph g;
        if (russian != (code >= 0x400 && code < 0x500)) continue;
        if (code == 0x142 || code == 0x431) {   // the game has currency signs "zl" and "rub" here
            for (int j = 0; j < f.count; j++)
                if (be16(d + head + 6 + j * 12) == code) put16(result + head + 6 + j * 12, 0xFFFF);
        } else if (code && find(&f, code, &g)) {
            continue;
        }
        if (!code || !(c >= 0 ? compose_cyrillic(&f, &sheet, c / 2, c & 1, &cell, &g)
                              : compose(&f, &sheet, i / 2, i & 1, &cell, &g))) continue;
        if (g.w > cell.w || g.h > cell.h) continue;
        if (x + g.w + 2 > big.w) { x = 2; y += row + 2; row = 0; }
        if (y + g.h + 2 > big.h) break;
        for (int j = 0; j < g.h; j++)
            memcpy(big.px + ((y + j) * big.w + x) * 4, cell.px + j * cell.w * 4, g.w * 4);
        put16(rec, code);
        put16(rec + 2, x);
        put16(rec + 4, y);
        put16(rec + 6, g.w);
        put16(rec + 8, g.h);
        put16(rec + 10, g.top);
        rec += 12;
        count++;
        x += g.w + 2;
        if (g.h > row) row = g.h;
    }
    for (int i = 0; russian && i < TWINS; i++) {
        for (int j = 0; j < f.count; j++) {
            if (be16(f.records + j * 12) != twins[i / 2].same + (i & 1) * 0x20u) continue;
            memcpy(rec, f.records + j * 12, 12);
            put16(rec, twins[i / 2].code + (i & 1) * 0x20u);
            rec += 12;
            count++;
        }
    }
    // A space that keeps French "!" and "?" on the line of their word
    int space = be16(d + head) / 4 - (int16_t) be16(d + head + 2);
    if (x + space + 2 > big.w) { x = 2; y += row + 2; row = 2; }
    put16(rec, 0xA0);
    put16(rec + 2, x);
    put16(rec + 4, y);
    put16(rec + 6, space);
    put16(rec + 8, 2);
    put16(rec + 10, 2);
    rec += 12;
    count++;
    big.h = y + row + 2;
    put16(result + head + 4, count);
    memcpy(result + head - 3, "pvr", 3);                // one font's picture is a .png
    *size = rec - result;
    put32(result + 4, *size - 8);
    put32(result + 12, *size - 16);

    free(picture->data);
    picture->data = save_pvr(&big, &picture->size);
    if (!picture->data) { free(result); result = NULL; }
done:
    free(d);
    free(p);
    free(sheet.px);
    free(big.px);
    free(cell.px);
    return result;
}

//---------------------------------------------------------------------- texts

static const char *translated(const char *table, unsigned size, const uint8_t *id, unsigned len) {
    for (const char *p = table; p < table + size; ) {
        const char *text = p + strlen(p) + 1;
        if (strlen(p) == len && memcmp(p, id, len) == 0) return text;
        p = text + strlen(text) + 1;
    }
    return NULL;
}

// "KA3D" size "TEXT" size, version, then chunks: LDAT (languages), LIDS (names of
// the texts) and one TXGP per language.  The translation takes the place of the
// English group, so the game needs no support for further languages.
static uint8_t *translate(const char *name, unsigned *size, i18n_read read) {
    unsigned n = 0;
    uint8_t *d = read(name, &n), *result = NULL;
    uLongf tsize = active->size;
    char *table = malloc(tsize + 2);
    if (!d || !table || n < 26 || memcmp(d + 8, "TEXT", 4) != 0) goto done;
    if (uncompress((Bytef *) table, &tsize, active->data, active->packed) != Z_OK) goto done;
    table[tsize] = table[tsize + 1] = 0;
    result = malloc(n + tsize);
    if (!result) goto done;

    const uint8_t *ids = NULL, *ids_end = NULL;
    int english = -1, group = 0;
    unsigned out = 18;
    memcpy(result, d, 18);
    for (unsigned o = 18; o + 8 <= n; ) {
        unsigned len = be32(d + o + 4);
        const uint8_t *body = d + o + 8, *end;
        if (len > n - o - 8) goto bad;
        end = body + len;
        memcpy(result + out, d + o, 8 + len);
        if (memcmp(d + o, "LDAT", 4) == 0) {
            const uint8_t *p = body + 2;
            for (int i = 0; p + 2 <= end; p += 2 + be16(p), i++)
                if (be16(p) == 5 && p + 7 <= end && memcmp(p + 2, "en_EN", 5) == 0) english = i;
        } else if (memcmp(d + o, "LIDS", 4) == 0) {
            ids = body + 2;
            ids_end = end;
        } else if (memcmp(d + o, "TXGP", 4) == 0 && group++ == english && ids) {
            uint8_t *w = result + out + 8;
            const uint8_t *id = ids, *p = body;
            while (p + 2 <= end) {
                unsigned tl = be16(p);
                if (p + 2 + tl > end) goto bad;
                const char *mine = id + 2 <= ids_end ? translated(table, tsize, id + 2, be16(id)) : NULL;
                const void *from = mine ? (const void *) mine : p + 2;
                unsigned use = mine ? strlen(mine) : tl;
                put16(w, use);
                memcpy(w + 2, from, use);
                w += 2 + use;
                p += 2 + tl;
                if (id + 2 <= ids_end) id += 2 + be16(id);
            }
            put32(result + out + 4, w - (result + out + 8));
        }
        out += 8 + be32(result + out + 4);
        o += 8 + len;
    }
    put32(result + 4, out - 8);
    put32(result + 12, out - 16);
    *size = out;
    goto done;
bad:
    free(result);
    result = NULL;
done:
    free(d);
    free(table);
    return result;
}

void *i18n_asset(const char *name, unsigned *size, i18n_read read) {
    if (!active) return NULL;
    if (strcmp(name, TEXTS) == 0) return translate(name, size, read);
    if (strncmp(name, FONT_DIR, sizeof(FONT_DIR) - 1) != 0) return NULL;
    const char *file = name + sizeof(FONT_DIR) - 1;
    for (int i = 0; i < 4; i++) {
        const size_t n = strlen(fonts[i]);
        if (strncmp(file, fonts[i], n) != 0 || file[n] != '.') continue;
        const bool table = strcmp(file + n, ".dat") == 0;
        if (!table && strcmp(file + n, ".pvr") != 0) return NULL;
        Made *want = table ? &made[i].table : &made[i].picture;
        if (!want->data) {
            char dat[96];
            snprintf(dat, sizeof(dat), FONT_DIR "%s.dat", fonts[i]);
            free(made[i].table.data);
            made[i].table.data = extend_font(dat, &made[i].table.size, read, &made[i].picture);
        }
        void *data = want->data;
        *size = want->size;
        want->data = NULL;
        return data;
    }
    return NULL;
}
