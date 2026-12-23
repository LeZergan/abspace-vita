// The game's OpenGL calls, run by a thread of their own on another core.  The main thread
// only notes a call and its arguments, and copies the vertices; vitaGL, the icons on top and
// the wait for the display happen here.  Calls that return something, or that hand over
// pixels, wait until the queue is empty and then run where they are made: all of loading,
// and nothing in a normal frame.  The main thread is never more than one frame ahead.
#include "utils/glqueue.h"
#include "draw.h"
#include "utils/glutil.h"
#include "utils/logger.h"
#include "utils/utils.h"
#include "reimpl/compat_extra.h"

#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <stdbool.h>
#include <string.h>

typedef uint32_t u32;
typedef void (*Call)(u32, u32, u32, u32, u32, u32);         // softfp: floats travel like integers
typedef struct { Call call; u32 words, a[6], data[]; } Record;

enum { WORDS = 128 * 1024, HEAD = sizeof(Record) / 4, MOST = 16 * 1024, BATCH = 1024 };
static u32 ring[WORDS] __attribute__((aligned(64)));
// Both only grow; the place in the ring is the remainder.
static u32 made, shown, done __attribute__((aligned(64)));  // written, handed over, finished
static int asleep;
static bool running;
static SceUID more = -1, frame_done = -1;

static int render(SceSize size, void *arg) {
    (void) size;
    __asm__ volatile("vmsr fpscr, %0" :: "r"(*(u32 *) arg));       // rounds as the main thread does
    u32 at = 0;
    for (;;) {
        while (at == __atomic_load_n(&shown, __ATOMIC_ACQUIRE)) {
            __atomic_store_n(&asleep, 1, __ATOMIC_SEQ_CST);
            if (at != __atomic_load_n(&shown, __ATOMIC_SEQ_CST)) { __atomic_store_n(&asleep, 0, __ATOMIC_SEQ_CST); break; }
            sceKernelWaitSema(more, 1, NULL);
        }
        const Record *const r = (const Record *) &ring[at % WORDS];
        if (r->call) r->call(r->a[0], r->a[1], r->a[2], r->a[3], r->a[4], r->a[5]);
        at += r->words;
        __atomic_store_n(&done, at, __ATOMIC_RELEASE);
    }
    return 0;
}

#if defined(DEBUG_SOLOADER) || defined(ABSPACE_TOUR)
#ifdef ABSPACE_TOUR
#define STATE_PRINT sceClibPrintf
#else
#define STATE_PRINT l_error
#endif
void glqueue_state(void) {
    extern int sceClibPrintf(const char *, ...);
    const Record *const r = (const Record *) &ring[done % WORDS];
    STATE_PRINT("gl: made %u shown %u done %u, asleep %d, next %p\n", (unsigned) made, (unsigned) shown, (unsigned) done, asleep, r->call);
}
#endif

static void hand_over(void) {
    if (shown == made) return;
    __atomic_store_n(&shown, made, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&asleep, __ATOMIC_SEQ_CST) && __atomic_exchange_n(&asleep, 0, __ATOMIC_SEQ_CST)) sceKernelSignalSema(more, 1);
}

static void room(u32 words) {
    if (made + words - __atomic_load_n(&done, __ATOMIC_ACQUIRE) <= WORDS) return;
    hand_over();
    while (made + words - __atomic_load_n(&done, __ATOMIC_ACQUIRE) > WORDS) sceKernelDelayThread(50);
}

static Record *record(void *call, u32 bytes) {
    const u32 words = HEAD + (bytes + 3) / 4, left = WORDS - made % WORDS;
    if (left < words + HEAD) {                      // never across the end
        room(left);
        Record *const gap = (Record *) &ring[made % WORDS];
        gap->call = NULL;
        gap->words = left;
        made += left;
    }
    room(words);
    Record *const r = (Record *) &ring[made % WORDS];
    r->call = (Call) call;
    r->words = words;
    made += words;
    return r;
}

static inline void noted(void) { if (made - shown >= BATCH) hand_over(); }

// One thread at a time asks: the main one, or, while the scripts draw, draw.c's.
static inline void my_turn(void) { if (draw_busy() && guest_on_main_thread()) draw_sync(); }

void glqueue_sync(void) {
    my_turn();
    if (!running) return;
    hand_over();
    while (__atomic_load_n(&done, __ATOMIC_ACQUIRE) != made) sceKernelDelayThread(20);
}

static bool queued(void) {
    my_turn();
    if (!running) return false;
#ifdef ABSPACE_CHECKS
    static unsigned strangers;
    if (!guest_on_main_thread() && !draw_on_thread() && !strangers++) l_error("GL call from another thread");
#endif
    return true;
}

static inline void note(void *call, u32 a, u32 b, u32 c, u32 d) {
    if (!queued()) { ((Call) call)(a, b, c, d, 0, 0); return; }
    u32 *const to = record(call, 0)->a;
    to[0] = a; to[1] = b; to[2] = c; to[3] = d;
    noted();
}

// ---- Vertices: the game hands over its own memory, which it fills again at once
enum { ATTRIBUTES = 16 };
typedef struct { u32 size, type, normalized, stride; const uint8_t *at; u32 buffer; } Attribute;
static Attribute attribute[ATTRIBUTES];
static u32 enabled, array_buffer;

static u32 bytes_of(const Attribute *a) {
    const u32 one = a->type == GL_BYTE || a->type == GL_UNSIGNED_BYTE ? 1 : a->type == GL_SHORT || a->type == GL_UNSIGNED_SHORT ? 2 : 4;
    return one * a->size;
}

typedef struct { u32 n, mode, first, count; struct { u32 index, size, type, normalized, stride, offset; } a[]; } Draw;

static void draw_now(const Draw *d, const uint8_t *vertices) {
    for (u32 i = 0; i < d->n; i++)
        glVertexAttribPointer(d->a[i].index, d->a[i].size, d->a[i].type, d->a[i].normalized, d->a[i].stride, vertices + d->a[i].offset);
    glDrawArrays(d->mode, d->first, d->count);
}

static void own_pointers(void) {                    // for a draw that is not queued
    for (u32 i = 0; i < ATTRIBUTES; i++) {
        const Attribute *const a = &attribute[i];
        if ((enabled >> i & 1) && a->size && !a->buffer) glVertexAttribPointer(i, a->size, a->type, a->normalized, a->stride, a->at);
    }
}

// A batch like the last one: three numbers and two for each vertex, triangles.
static struct { bool known; uint8_t place, uv; } layout;

static void q_glDrawArrays(GLenum mode, GLint first, GLsizei count) {
    if (count <= 0) return;
    if (queued()) {
        struct { const uint8_t *from, *to; u32 stride, offset; } part[ATTRIBUTES];
        u32 parts = 0, n = 0, bytes = 0;
        uint8_t index[ATTRIBUTES], where[ATTRIBUTES];
        const u32 vertices = first + count;
        for (u32 i = 0; i < ATTRIBUTES; i++) {
            const Attribute *const a = &attribute[i];
            if (!(enabled >> i & 1) || !a->size || a->buffer) continue;
            const u32 size = bytes_of(a), stride = a->stride ? a->stride : size;
            const uint8_t *const to = a->at + (vertices - 1) * stride + size;
            u32 p = 0;                              // several in one record of the game's go together
            while (p < parts && !(part[p].stride == stride && a->at < part[p].from + stride && part[p].from < a->at + stride)) p++;
            if (p == parts) { part[p].from = a->at; part[p].to = to; part[p].stride = stride; parts++; }
            else {
                if (a->at < part[p].from) part[p].from = a->at;
                if (to > part[p].to) part[p].to = to;
            }
            index[n] = i;
            where[n++] = p;
        }
        for (u32 p = 0; p < parts; p++) { part[p].offset = bytes; bytes += (part[p].to - part[p].from + 3) & ~3u; }
        const u32 head = sizeof(Draw) + n * sizeof(((Draw *) 0)->a[0]);
        if (head + bytes <= MOST * 4) {
            Record *const r = record(draw_now, head + bytes);
            Draw *const d = (Draw *) r->data;
            uint8_t *const copy = (uint8_t *) r->data + head;
            d->n = n; d->mode = mode; d->first = first; d->count = count;
            for (u32 i = 0; i < n; i++) {
                const Attribute *const a = &attribute[index[i]];
                d->a[i].index = index[i];
                d->a[i].size = a->size;
                d->a[i].type = a->type;
                d->a[i].normalized = a->normalized;
                d->a[i].stride = a->stride;
                d->a[i].offset = part[where[i]].offset + (a->at - part[where[i]].from);
            }
            for (u32 p = 0; p < parts; p++) memcpy(copy + part[p].offset, part[p].from, part[p].to - part[p].from);
            r->a[0] = (u32) (uintptr_t) d;
            r->a[1] = (u32) (uintptr_t) copy;
            layout.known = false;
            if (n == 2 && mode == GL_TRIANGLES && d->a[0].type == GL_FLOAT && d->a[1].type == GL_FLOAT && d->a[0].size + d->a[1].size == 5 &&
                (d->a[0].size == 3 || d->a[1].size == 3)) {
                const bool first_is = d->a[0].size == 3;
                layout.place = d->a[!first_is].index;
                layout.uv = d->a[first_is].index;
                layout.known = true;
            }
            noted();
            return;
        }
        glqueue_sync();
    }
    layout.known = false;
    own_pointers();
    glDrawArrays(mode, first, count);
}

typedef struct { u32 place, uv, texture, count; } Batch;

static void batch_now(const Batch *b, const uint8_t *vertices) {
    if (b->texture) glBindTexture(GL_TEXTURE_2D, b->texture);
    glEnableVertexAttribArray(b->place);
    glEnableVertexAttribArray(b->uv);
    glVertexAttribPointer(b->place, 3, GL_FLOAT, GL_FALSE, 12, vertices);
    glVertexAttribPointer(b->uv, 2, GL_FLOAT, GL_FALSE, 8, vertices + b->count * 12);
    glDrawArrays(GL_TRIANGLES, 0, b->count);
    glDisableVertexAttribArray(b->place);
    glDisableVertexAttribArray(b->uv);
}

u32 glqueue_mark(void) { return made; }

bool glqueue_layout(void) { return running && layout.known; }

bool glqueue_batch(u32 texture, const void *place, const void *uv, u32 count) {
    if (!running || !layout.known || sizeof(Batch) + count * 20 > MOST * 4) return false;
    Record *const r = record(batch_now, sizeof(Batch) + count * 20);
    Batch *const b = (Batch *) r->data;
    *b = (Batch) { layout.place, layout.uv, texture, count };
    memcpy(b + 1, place, count * 12);
    memcpy((uint8_t *) (b + 1) + count * 12, uv, count * 8);
    r->a[0] = (u32) (uintptr_t) b;
    r->a[1] = (u32) (uintptr_t) (b + 1);
    noted();
    return true;
}

#ifdef ABSPACE_CHECKS
// Did the engine itself, since `from`, ask for just what glqueue_batch() would do?
bool glqueue_was_batch(u32 from, u32 texture, const void *place, const void *uv, u32 count) {
    u32 on = 0, off = 0, binds = 0, draws = 0;
    for (u32 at = from; at != made;) {
        const Record *const r = (const Record *) &ring[at % WORDS];
        at += r->words;
        const void *const call = (const void *) r->call;
        if (!call) continue;
        if (call == (void *) glBindTexture) { if (r->a[0] != GL_TEXTURE_2D || r->a[1] != texture || draws) return false; binds++; }
        else if (call == (void *) glEnableVertexAttribArray) { if (draws) return false; on |= 1u << r->a[0]; }
        else if (call == (void *) glDisableVertexAttribArray) { if (!draws) return false; off |= 1u << r->a[0]; }
        else if (call == (void *) draw_now) {
            const Draw *const d = (const Draw *) r->data;
            const uint8_t *const data = (const uint8_t *) (uintptr_t) r->a[1];
            if (draws++ || d->n != 2 || d->mode != GL_TRIANGLES || d->first || d->count != count) return false;
            for (int i = 0; i < 2; i++) {
                const bool p = d->a[i].index == layout.place;
                const u32 size = p ? 12 : 8, step = d->a[i].stride ? d->a[i].stride : size;
                if ((!p && d->a[i].index != layout.uv) || d->a[i].type != GL_FLOAT || d->a[i].size * 4 != size) return false;
                for (u32 v = 0; v < count; v++)
                    if (memcmp(data + d->a[i].offset + v * step, (const uint8_t *) (p ? place : uv) + v * size, size)) return false;
            }
        } else return false;
    }
    const u32 both = 1u << layout.place | 1u << layout.uv;
    return draws == 1 && on == both && off == both && binds == (texture != 0);
}
#endif

static void q_glDrawElements(GLenum mode, GLsizei count, GLenum type, const void *indices) {
    glqueue_sync();
    own_pointers();
    glDrawElements(mode, count, type, indices);
}

static void q_glVertexAttribPointer(GLuint i, GLint size, GLenum type, GLboolean normalized, GLsizei stride, const void *at) {
    if (i >= ATTRIBUTES) return;
    attribute[i] = (Attribute) { size, type, normalized, stride, at, array_buffer };
    if (!array_buffer) return;                      // goes with the draw
    if (!queued()) { glVertexAttribPointer(i, size, type, normalized, stride, at); return; }
    u32 *const a = record(glVertexAttribPointer, 0)->a;
    a[0] = i; a[1] = size; a[2] = type; a[3] = normalized; a[4] = stride; a[5] = (u32) (uintptr_t) at;
    noted();
}

static void q_glEnableVertexAttribArray(GLuint i) { if (i < 32) enabled |= 1u << i; note(glEnableVertexAttribArray, i, 0, 0, 0); }
static void q_glDisableVertexAttribArray(GLuint i) { if (i < 32) enabled &= ~(1u << i); note(glDisableVertexAttribArray, i, 0, 0, 0); }
static void q_glBindBuffer(GLenum target, GLuint b) { if (target == GL_ARRAY_BUFFER) array_buffer = b; note(glBindBuffer, target, b, 0, 0); }

static void q_glUniformMatrix4fv(GLint location, GLsizei count, GLboolean transpose, const GLfloat *value) {
    if (count <= 0 || count > 64 || !queued()) { glqueue_sync(); glUniformMatrix4fv(location, count, transpose, value); return; }
    Record *const r = record(glUniformMatrix4fv, count * 64);
    memcpy(r->data, value, count * 64);
    r->a[0] = location; r->a[1] = count; r->a[2] = transpose; r->a[3] = (u32) (uintptr_t) r->data;
    noted();
}

// ---- Calls that only set something
#define NOTE1(f) static void q_##f(u32 a) { note(f, a, 0, 0, 0); }
#define NOTE2(f) static void q_##f(u32 a, u32 b) { note(f, a, b, 0, 0); }
#define NOTE3(f) static void q_##f(u32 a, u32 b, u32 c) { note(f, a, b, c, 0); }
#define NOTE4(f) static void q_##f(u32 a, u32 b, u32 c, u32 d) { note(f, a, b, c, d); }
NOTE1(glActiveTexture) NOTE1(glBlendEquation) NOTE1(glClear) NOTE1(glCullFace) NOTE1(glDepthFunc) NOTE1(glDepthMask)
NOTE1(glDisable) NOTE1(glEnable) NOTE1(glFrontFace) NOTE1(glUseProgram)
NOTE2(glBindFramebuffer) NOTE2(glBindRenderbuffer) NOTE2(glBindTexture) NOTE2(glBlendFunc) NOTE2(glUniform1f) NOTE2(glUniform1i)
NOTE3(glTexParameteri)
NOTE4(glClearColor) NOTE4(glScissor) NOTE4(glViewport)
static void q_glUniform4f(u32 l, u32 x, u32 y, u32 z, u32 w) {
    if (!queued()) { ((Call) glUniform4f)(l, x, y, z, w, 0); return; }
    u32 *const a = record(glUniform4f, 0)->a;
    a[0] = l; a[1] = x; a[2] = y; a[3] = z; a[4] = w;
    noted();
}
static void q_glFlush(void) { }                     // the end of the frame does it

// ---- Calls that need an answer, or that read the game's memory at length
#define WAIT(type, f, parameters, arguments) static type q_##f parameters { glqueue_sync(); return f arguments; }
WAIT(void, glAttachShader, (GLuint p, GLuint s), (p, s))
WAIT(void, glBufferData, (GLenum t, GLsizei n, const void *d, GLenum u), (t, n, d, u))
WAIT(void, glCompileShader_soloader, (GLuint s), (s))
WAIT(void, glCompressedTexImage2D, (GLenum t, GLint l, GLenum i, GLsizei w, GLsizei h, GLint b, GLsizei n, const void *d), (t, l, i, w, h, b, n, d))
WAIT(void, glCopyTexImage2D, (GLenum t, GLint l, GLenum i, GLint x, GLint y, GLsizei w, GLsizei h, GLint b), (t, l, i, x, y, w, h, b))
WAIT(GLuint, glCreateProgram, (void), ())
WAIT(GLuint, glCreateShader, (GLenum t), (t))
static void q_glDeleteBuffers(GLsizei n, const GLuint *b) {
    glqueue_sync();
    for (int i = 0; i < n; i++) if (b[i] == array_buffer) array_buffer = 0;
    glDeleteBuffers(n, b);
}
WAIT(void, glDeleteFramebuffers, (GLsizei n, const GLuint *b), (n, b))
WAIT(void, glDeleteProgram, (GLuint p), (p))
WAIT(void, glDeleteRenderbuffers, (GLsizei n, const GLuint *b), (n, b))
WAIT(void, glDeleteShader, (GLuint s), (s))
WAIT(void, glDeleteTextures, (GLsizei n, const GLuint *t), (n, t))
WAIT(void, glFramebufferRenderbuffer, (GLenum t, GLenum a, GLenum r, GLuint b), (t, a, r, b))
WAIT(void, glFramebufferTexture2D, (GLenum t, GLenum a, GLenum x, GLuint b, GLint l), (t, a, x, b, l))
WAIT(void, glGenBuffers, (GLsizei n, GLuint *b), (n, b))
WAIT(void, glGenFramebuffers, (GLsizei n, GLuint *b), (n, b))
WAIT(void, glGenRenderbuffers, (GLsizei n, GLuint *b), (n, b))
WAIT(void, glGenTextures, (GLsizei n, GLuint *b), (n, b))
WAIT(void, glGetActiveUniform, (GLuint p, GLuint i, GLsizei m, GLsizei *l, GLint *s, GLenum *t, GLchar *n), (p, i, m, l, s, t, n))
WAIT(GLint, glGetAttribLocation, (GLuint p, const GLchar *n), (p, n))
WAIT(void, glGetIntegerv, (GLenum n, GLint *v), (n, v))
WAIT(void, glGetProgramInfoLog, (GLuint p, GLsizei m, GLsizei *l, GLchar *t), (p, m, l, t))
WAIT(void, glGetProgramiv, (GLuint p, GLenum n, GLint *v), (p, n, v))
WAIT(void, glGetShaderInfoLog, (GLuint p, GLsizei m, GLsizei *l, GLchar *t), (p, m, l, t))
WAIT(void, glGetShaderiv, (GLuint p, GLenum n, GLint *v), (p, n, v))
WAIT(GLint, glGetUniformLocation, (GLuint p, const GLchar *n), (p, n))
WAIT(void, glLinkProgram, (GLuint p), (p))
WAIT(void, glPixelStorei, (GLenum n, GLint v), (n, v))
WAIT(void, glReadPixels, (GLint x, GLint y, GLsizei w, GLsizei h, GLenum f, GLenum t, void *d), (x, y, w, h, f, t, d))
WAIT(void, glRenderbufferStorage, (GLenum t, GLenum f, GLsizei w, GLsizei h), (t, f, w, h))
WAIT(void, glShaderSource_soloader, (GLuint s, GLsizei n, const GLchar **t, const GLint *l), (s, n, t, l))
WAIT(void, glTexImage2D, (GLenum t, GLint l, GLint i, GLsizei w, GLsizei h, GLint b, GLenum f, GLenum y, const void *d), (t, l, i, w, h, b, f, y, d))
WAIT(void, glTexSubImage2D, (GLenum t, GLint l, GLint x, GLint y, GLsizei w, GLsizei h, GLenum f, GLenum k, const void *d), (t, l, x, y, w, h, f, k, d))

void *glqueue_function(const char *name) {
#define Q(f) { #f, q_##f }
    static const struct { const char *name; void *to; } all[] = {
        Q(glActiveTexture), Q(glBlendEquation), Q(glClear), Q(glCullFace), Q(glDepthFunc), Q(glDepthMask), Q(glDisable), Q(glEnable),
        Q(glFrontFace), Q(glUseProgram), Q(glBindFramebuffer), Q(glBindRenderbuffer), Q(glBindTexture), Q(glBlendFunc), Q(glUniform1f),
        Q(glUniform1i), Q(glTexParameteri), Q(glClearColor), Q(glScissor), Q(glViewport), Q(glUniform4f), Q(glFlush), Q(glDrawArrays),
        Q(glDrawElements), Q(glVertexAttribPointer), Q(glEnableVertexAttribArray), Q(glDisableVertexAttribArray), Q(glBindBuffer),
        Q(glUniformMatrix4fv), Q(glAttachShader), Q(glBufferData), Q(glCompressedTexImage2D), Q(glCopyTexImage2D), Q(glCreateProgram),
        Q(glCreateShader), Q(glDeleteBuffers), Q(glDeleteFramebuffers), Q(glDeleteProgram), Q(glDeleteRenderbuffers), Q(glDeleteShader),
        Q(glDeleteTextures), Q(glFramebufferRenderbuffer), Q(glFramebufferTexture2D), Q(glGenBuffers), Q(glGenFramebuffers),
        Q(glGenRenderbuffers), Q(glGenTextures), Q(glGetActiveUniform), Q(glGetAttribLocation), Q(glGetIntegerv), Q(glGetProgramInfoLog),
        Q(glGetProgramiv), Q(glGetShaderInfoLog), Q(glGetShaderiv), Q(glGetUniformLocation), Q(glLinkProgram), Q(glPixelStorei),
        Q(glReadPixels), Q(glRenderbufferStorage), Q(glTexImage2D), Q(glTexSubImage2D),
        { "glCompileShader", q_glCompileShader_soloader }, { "glShaderSource", q_glShaderSource_soloader },
    };
    for (unsigned i = 0; i < sizeof(all) / sizeof(*all); i++) if (!strcmp(all[i].name, name)) return all[i].to;
    return NULL;
}

// ---- The end of a frame
#ifdef ABSPACE_TOUR
#include <psp2/kernel/processmgr.h>
unsigned present_us, swap_wait_us;                  // see stats.c
SceUID render_thread = -1;
#define TIMED(sum, what) do { const unsigned t_ = sceKernelGetProcessTimeLow(); what; sum += sceKernelGetProcessTimeLow() - t_; } while (0)
#else
#define TIMED(sum, what) what
#endif
static void frame_ends(void) {
    TIMED(present_us, gl_present());
    sceKernelSignalSema(frame_done, 1);
}

static void swap_now(void) {
    static bool tried;
    if (!tried) {
        tried = true;
        static u32 mode;
        __asm__ volatile("vmrs %0, fpscr" : "=r"(mode));
        more = sceKernelCreateSema("gl more", 0, 0, 1, NULL);
        frame_done = sceKernelCreateSema("gl frame", 0, 1, 2, NULL);
        const SceUID thread = sceKernelCreateThread("render", render, 0x10000100, 512 * 1024, 0, SCE_KERNEL_CPU_MASK_USER_2, NULL);
#ifdef ABSPACE_TOUR
        render_thread = thread;
#endif
        u32 *const argument = &mode;
        if (more >= 0 && frame_done >= 0 && thread >= 0 && sceKernelStartThread(thread, sizeof(mode), argument) >= 0) running = true;
        else l_error("no render thread; drawing on the main one");
    }
    if (!running) { gl_present(); return; }
    record(frame_ends, 0);
    hand_over();
    const unsigned t = sceKernelGetProcessTimeLow();
    sceKernelWaitSema(frame_done, 1, NULL);         // the frame before this one
    const unsigned waited = sceKernelGetProcessTimeLow() - t;
    // Down fast, up slowly: when it gets tight, the frames are to overlap at once (draw.c)
    draw_slack = waited < 500 ? (draw_slack + waited) / 2 : (draw_slack * 7 + (waited < 20000 ? waited : 20000)) / 8;
#ifdef ABSPACE_TOUR
    swap_wait_us += waited;
#endif
}

void glqueue_swap(void) { if (!draw_swap(swap_now)) swap_now(); }
