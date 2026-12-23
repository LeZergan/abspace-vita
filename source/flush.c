// The engine sends its sprites to OpenGL in batches, some thirty per frame, and sets up a
// shader for each by comparing names.  Nearly always only the texture and the vertices are
// others than in the batch before; such a batch goes to the render thread as one record.
#include "physics.h"
#include "utils/glqueue.h"
#include "utils/logger.h"

#include <so_util/so_util.h>
#include <string.h>

#define AT(p, off, type) (*(__typeof__(type) *) ((uint8_t *) (p) + (off)))
#define VIRTUAL(o, off, type) AT(AT(o, 0, uint8_t *), off, type)

// All that a batch's look depends on, the texture and the vertices apart
typedef struct { const void *gfx, *material; uint32_t clip[4], alpha[2], matrix[3][16]; } Look;
static struct { bool known; uint32_t mark; Look look; } last;
static void (*flush_original)(uint8_t *b);
static void (*release)(void *object);
static uint8_t *const *gl_state;            // what the engine last told OpenGL
enum { ACTIVE_UNIT = 736, BOUND = 740, TEXTURE0 = 0x84c0 };

static void look_at(Look *l, uint8_t *b) {
    uint8_t *const gfx = AT(b, 168, uint8_t *);
    l->gfx = gfx;
    l->material = AT(b, 176, void *);
    memcpy(l->clip, b + 8, 16);
    memcpy(l->alpha, b + 72, 8);
    memcpy(l->matrix[0], b + 88, 64);
    memcpy(l->matrix[1], VIRTUAL(gfx, 132, const void *(*)(void *))(gfx), 64);
    memcpy(l->matrix[2], VIRTUAL(gfx, 128, const void *(*)(void *))(gfx), 64);
}

static void flush(uint8_t *b) {
    const uint8_t *const v = AT(b, 180, const uint8_t *), *const uv = AT(b, 192, const uint8_t *);
    const uint32_t bytes = AT(b, 184, const uint8_t *) - v, n = bytes / 12;
    if (!AT(b, 216, uint8_t) || !AT(b, 172, void *) || !AT(b, 176, void *) || AT(b, 164, int) != 2 || !n || bytes != n * 12 ||
        (uint32_t) (AT(b, 196, const uint8_t *) - uv) != n * 8 || AT(b, 204, void *) != AT(b, 208, void *)) {
        last.known = false;
        flush_original(b);
        return;
    }
    Look look;
    look_at(&look, b);
    uint8_t *const state = *gl_state;
    if (!last.known || last.mark != glqueue_mark() || memcmp(&look, &last.look, sizeof(look)) || AT(state, ACTIVE_UNIT, uint32_t) != TEXTURE0) {
        last.known = false;
        flush_original(b);
        if (!glqueue_layout()) return;
        last.look = look;
        last.mark = glqueue_mark();
        last.known = true;
        return;
    }
    uint8_t *const image = AT(b, 172, uint8_t *);
    const uint8_t *const texture = VIRTUAL(image, 64, const uint8_t *(*)(void *))(image);
    const uint32_t name = AT(texture, 12, const uint32_t);
    const bool bind = name != AT(state, BOUND, uint32_t);
#ifdef ABSPACE_CHECKS
    static unsigned batches, bad;
    static uint8_t copy[65536];
    if (n * 20 <= sizeof(copy)) { memcpy(copy, v, n * 12); memcpy(copy + n * 12, uv, n * 8); }
    const uint32_t from = glqueue_mark();
    flush_original(b);
    if (n * 20 <= sizeof(copy) && !glqueue_was_batch(from, bind ? name : 0, copy, copy + n * 12, n)) bad++;
    if (!(++batches % 5000)) l_info("FLUSHTEST batches %u bad %u", batches, bad);
    last.mark = glqueue_mark();
#else
    if (!glqueue_batch(bind ? name : 0, v, uv, n)) {
        last.known = false;
        flush_original(b);
        return;
    }
    last.mark = glqueue_mark();
    AT(state, BOUND, uint32_t) = name;
    AT(look.gfx, 32, int)++;
    void *const material = AT(b, 176, void *);
    AT(b, 184, const void *) = v;
    AT(b, 196, const void *) = uv;
    AT(b, 172, void *) = NULL;
    AT(b, 176, void *) = NULL;
    AT(b, 216, uint8_t) = 0;
    release(image);
    release(material);
    AT(b, 216, uint8_t) = 1;
#endif
}

void flush_install(so_module *mod) {
    enum { FLUSH = 0x2f1a88, RELEASE = 0x3b132c, STATE_LOAD = 0x2cabe8, STATE_ADD = 0x2cabf4, STATE_OFFSET = 0x2cb124 };
    static const uint32_t start[2] = { 0xe5d030d8, 0xe92d4ff0 };
    const uint32_t base = (uint32_t) mod->text_base;
    if (memcmp((void *) (base + FLUSH), start, 8) || *(uint32_t *) (base + RELEASE) != 0xe92d4010 ||
        *(uint32_t *) (base + STATE_LOAD) != 0xe59f5534 || *(uint32_t *) (base + STATE_ADD) != 0xe79f5005) {
        l_warn("flush: unknown code; keeping it");
        return;
    }
    uint32_t *const old = (uint32_t *) so_alloc_code(mod, 16);
    if (!old) return;
    gl_state = (uint8_t *const *) (uintptr_t) (base + STATE_ADD + 8 + *(uint32_t *) (base + STATE_OFFSET));
    release = (void *) (base + RELEASE);
    const uint32_t go_on[4] = { start[0], start[1], 0xe51ff004u, base + FLUSH + 8 };
    so_write(old, go_on, sizeof(go_on));
    flush_original = (void *) old;
    const uint32_t jump[2] = { 0xe51ff004u, (uint32_t) (uintptr_t) flush };
    so_write((void *) (base + FLUSH), jump, sizeof(jump));
    l_success("flush: short way installed");
}
