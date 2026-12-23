// The game starts by reading some 1500 files one after another on the main thread: it
// unpacks textures and turns every sound effect into PCM.  The order never changes, so
// two threads work through the list ahead of it (vita/boot_order.h, made by
// _analysis/vita/order.py) and the game finds the results ready.  Anything not on the
// list, or not reached yet, is loaded the ordinary way.
//
// Some 320 of those files are sound effects, and decoding them all takes longer than the
// rest.  The game only wants them in memory, so it gets each at once at its full length
// (vita/sound_sizes.h) but still silent, and the threads fill them in when the loading is
// done, the sounds of the buttons first.
//
// Sounds go through the game's own mpg123, called exactly as the game calls it, so the
// PCM is the same.  A sound is recognised by its name and by comparing parts of the file.
#include "preload.h"
#include "reimpl/apk.h"
#include "utils/logger.h"
#include "vita/boot_order.h"
#include "vita/sound_sizes.h"

#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

// Test builds print what the main thread reads, for order.py
#if defined(DEBUG_SOLOADER) || defined(ABSPACE_SAMPLER)
#define PRELOAD_TRACE(name) sceClibPrintf("reads: %s\n", name)
#else
#define PRELOAD_TRACE(name) ((void) 0)
#endif

enum { AHEAD = 14 << 20, STALE = 60, FEED = 2048 };
enum { TODO, BUSY, READY, GONE };

typedef struct { uint32_t hash; uint8_t state, pcm; void *data; uint8_t *file; unsigned size, file_size; uint8_t probe[64]; const uint32_t *known; } Job;
enum { JOBS = sizeof(boot_order) / sizeof(*boot_order) };
static Job jobs[JOBS];
static int next_job, seen;                  // for the threads; the furthest the game has come
static uint64_t seen_at;
static size_t waiting;                      // bytes ready but not taken
static bool on;
// The kernel's own lock and condition: the pthread library's look for news 2000 times a second, and now and then lose
// a wake-up, which froze the game on its way to another world.
static SceKernelLwMutexWork lock;
static SceKernelLwCondWork changed;
__attribute__((constructor)) static void lock_make(void) {
    sceKernelCreateLwMutex(&lock, "preload", 0, 0, NULL);
    sceKernelCreateLwCond(&changed, "preload", 0, &lock, NULL);
}
static void take_lock(void) { sceKernelLockLwMutex(&lock, 1, NULL); }
static void give_lock(void) { sceKernelUnlockLwMutex(&lock, 1); }
static void news(void) { sceKernelSignalLwCondAll(&changed); }
static void wait_news(void) { sceKernelWaitLwCond(&changed, NULL); }       // idle threads only
// The game waits for a thread that is at work: it looks for itself, so that nothing can keep it here.
#define WAIT_WHILE(busy) while (busy) { give_lock(); sceKernelDelayThread(300); take_lock(); }
static SceUID main_thread;

// ---- The game's mpg123 --------------------------------------------------------------
static struct {
    int (*init)(void);
    void *(*create)(const char *decoder, int *error);
    int (*open_feed)(void *);
    int (*feed)(void *, const uint8_t *, size_t);
    int (*decode)(void *, const uint8_t *, size_t, uint8_t *, size_t, size_t *);
    int (*format)(void *, long *, int *, int *);
    int (*tell)(void *);
    int (*feedseek)(void *, int offset, int whence, int *input);
    void (*destroy)(void *);
} mpg;
enum { NEED_MORE = -10, NEW_FORMAT = -11 };

static uint32_t hash_of(const char *s) {
    uint32_t h = 2166136261u;
    while (*s) h = (h ^ (uint8_t) *s++) * 16777619u;
    return h;
}

static bool is_mp3(const char *name) {
    size_t n = strlen(name);
    return n > 4 && strcmp(name + n - 4, ".mp3") == 0;
}

#if defined(DEBUG_SOLOADER) || defined(ABSPACE_TOUR)
// For a hang, see main.c: how far each of the two threads is
static volatile int stage[2];
static __thread int thread_number = -1;
#define STAGE(n) do { if (thread_number >= 0) stage[thread_number] = n; } while (0)
#else
#define STAGE(n) (void) 0
#endif

static uint8_t *decode_all(const uint8_t *in, size_t size, unsigned *out_size) {
    int error = 0, rate_ch, encoding, r;
    long rate;
    void *m = mpg.create(NULL, &error);
    if (!m) return NULL;
    uint8_t *out = NULL;
    size_t at = 0, have = 0, room = 0, done;
    if (error || mpg.open_feed(m)) goto fail;
    do {                                        // as the game's constructor does
        size_t n = size - at < FEED ? size - at : FEED;
        if (!n) goto fail;
        done = 0;
        r = mpg.decode(m, in + at, n, NULL, 0, &done);
        at += n;
    } while (r == NEED_MORE);
    if (r != NEW_FORMAT) goto fail;
    mpg.format(m, &rate, &rate_ch, &encoding);
    const uint8_t *next = NULL;
    size_t n = 0;
    for (;;) {                                  // and as its reader does
        if (room - have < 32768) {
            room = room ? room + room / 2 + 32768 : size * 8 + 65536;
            uint8_t *more = realloc(out, room);
            if (!more) goto fail;
            out = more;
        }
        done = 0;
        r = mpg.decode(m, next, n, out + have, room - have, &done);
        have += done;
        next = NULL;
        n = 0;
        if (r == -12) break;                    // MPG123_DONE
        if (r == NEED_MORE) {
            if (at == size) break;
            n = size - at < FEED ? size - at : FEED;
            next = in + at;
            at += n;
        } else if (r != 0) goto fail;           // a new format or an error: not for here
        else if (!done) goto fail;
    }
    mpg.destroy(m);
    *out_size = have;
    uint8_t *fit = realloc(out, have ? have : 1);
    return fit ? fit : out;
fail:
    free(out);
    mpg.destroy(m);
    return NULL;
}

static uint32_t probe_at(uint32_t size) { return size / 2; }

// ---- WebP pictures --------------------------------------------------------------------
// Decoding one takes the main thread up to half a second.  A thread that has just read
// one decodes it as well, with the game's own libwebp, and the game gets the pixels.
typedef struct { int mode, width, height, external; uint8_t *pixels; int stride; uint32_t size; uint8_t rest[132]; } WebpOutput;
typedef struct { uint8_t input[40]; WebpOutput out; } WebpConfig;       // more than either version of the library has
typedef struct { uint8_t *pixels; uint32_t file_size; int width, height, mode; uint8_t probe[64]; uint32_t age; } Picture;
static int (*webp_decode)(const uint8_t *data, uint32_t size, WebpConfig *config);
enum { PICTURES = 8 };
static Picture pictures[PICTURES];
static uint32_t picture_age;

static bool webp_size(const uint8_t *d, uint32_t size, int *w, int *h) {
    if (size < 64 || memcmp(d, "RIFF", 4) || memcmp(d + 8, "WEBP", 4)) return false;
    if (!memcmp(d + 12, "VP8X", 4)) { *w = 1 + (d[24] | d[25] << 8 | d[26] << 16); *h = 1 + (d[27] | d[28] << 8 | d[29] << 16); }
    else if (!memcmp(d + 12, "VP8 ", 4)) { *w = (d[26] | d[27] << 8) & 0x3fff; *h = (d[28] | d[29] << 8) & 0x3fff; }
    else return false;
    return *w > 0 && *h > 0 && *w <= 2048 && *h <= 2048;
}

static uint32_t picture_prepare(const uint8_t *data, uint32_t size) {
    Picture p = { .file_size = size, };
    if (!webp_decode || !webp_size(data, size, &p.width, &p.height)) return 0;
    // The game wants RGB for a picture without transparency, else RGBA with colours multiplied.
    p.mode = !memcmp(data + 12, "VP8X", 4) && (data[20] & 0x10) ? 7 : 0;
    const int pixel = p.mode ? 4 : 3;
    if (!(p.pixels = calloc(p.width * p.height, pixel))) return 0;        // zeroed, as the game does it
    WebpConfig c;
    memset(&c, 0, sizeof(c));
    c.out.mode = p.mode;
    c.out.external = 1;
    c.out.pixels = p.pixels;
    c.out.stride = p.width * pixel;
    c.out.size = p.width * p.height * pixel;
    if (webp_decode(data, size, &c)) { free(p.pixels); return 0; }
    memcpy(p.probe, data + probe_at(size), sizeof(p.probe));
    STAGE(5);
    take_lock();
    Picture *at = pictures;                     // a free place, else the oldest
    for (Picture *q = pictures; q < pictures + PICTURES; q++) if (at->pixels && (!q->pixels || q->age < at->age)) at = q;
    uint8_t *old = at->pixels;
    p.age = ++picture_age;
    *at = p;
    give_lock();
    free(old);
    return c.out.size;
}

static void pictures_drop(void) {               // with the lock held
    for (int i = 0; i < PICTURES; i++) { free(pictures[i].pixels); pictures[i].pixels = NULL; }
}

static int webp_decode_c(const uint8_t *data, uint32_t size, WebpConfig *c) {
    uint8_t *pixels = NULL;
    if (data && size > 128 && c && c->out.external) {
        take_lock();
        for (Picture *p = pictures; p < pictures + PICTURES; p++) {
            if (!p->pixels || p->file_size != size || memcmp(p->probe, data + probe_at(size), sizeof(p->probe))) continue;
            if (p->mode == c->out.mode && c->out.stride == p->width * (p->mode ? 4 : 3) && c->out.size == (uint32_t) (p->height * c->out.stride)) {
                pixels = p->pixels;
                p->pixels = NULL;
            } else l_warn("preload: webp %dx%d mode %d stride %d size %u asked", p->width, p->height, c->out.mode, c->out.stride, c->out.size);
        }
        give_lock();
    }
    if (!pixels) return webp_decode(data, size, c);
#ifdef ABSPACE_CHECKS
    const int e = webp_decode(data, size, c);
    l_info("WEBPTEST size %u bad %d", size, e || memcmp(c->out.pixels, pixels, c->out.size));
#endif
    memcpy(c->out.pixels, pixels, c->out.size);
    free(pixels);
    return 0;
}

static bool is_webp(const char *name) {
    const size_t n = strlen(name);
    return n > 5 && !strcmp(name + n - 5, ".webp");
}

static uint32_t hash_bytes(const uint8_t *b) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < 64; i++) h = (h ^ b[i]) * 16777619u;
    return h;
}

// Whether this is the very file whose decoded size is on the list.
static bool is_known(const Job *j) {
    return j->known && j->known[1] == j->file_size && j->known[2] == hash_bytes(j->probe);
}

static void prepare(Job *j, const char *name) {
    if (!j->pcm) {
        j->data = asset_make(name, &j->size);
        if (j->data && is_webp(name)) picture_prepare(j->data, j->size);
        return;
    }
    char path[300];
    strcpy(path, "assets/");
    strncat(path, name, sizeof(path) - 8);
    const apk_entry *e = apk_find(path);
    if (!e || e->usize < 256) return;
    uint8_t *file = malloc(e->usize + 1);
    if (file && apk_extract(e, file, false)) {
        j->file_size = e->usize;
        memcpy(j->probe, file + probe_at(e->usize), sizeof(j->probe));
        file[e->usize] = 0;
        if (is_known(j)) {                      // later, see sound_next()
            j->file = file;
            return;
        }
        j->data = decode_all(file, e->usize, &j->size);
#ifdef ABSPACE_CHECKS
        l_info("PCM 0x%x, %u, 0x%x, %u", (unsigned) hash_of(name), (unsigned) e->usize, (unsigned) hash_bytes(j->probe), j->size);     // for sounds.py
#endif
    }
    if (j->data) j->file = file;                // the game opens it as well
    else free(file);
}

static void drop(Job *j) {
    free(j->data);
    free(j->file);
    waiting -= j->size;
    j->data = NULL;
    j->file = NULL;
    j->state = GONE;
}

// ---- The files of a world ----------------------------------------------------------------
// When the game changes to another world, vita.lua names the groups of sheets that are
// about to be loaded.  The threads start on all of them, on the pictures that take longest
// first, while the main thread works through them in its own order.
enum { FILES = 128, WORLD_AHEAD = 14 << 20, FORGET = 4 * 1000 * 1000 };
typedef struct { uint32_t hash; const apk_entry *entry; uint8_t state; void *data; unsigned size, held; } File;
static File files[FILES];
static int file_count;
static size_t held;                         // bytes ready but not taken
static uint64_t last_use;
#define IMAGES "assets/data/images/1024x768_android/"

static const char *file_name(const File *f) { return f->entry->name + 7; }     // without "assets/"

static void files_drop(void) {              // all but those being prepared
    int n = 0;
    for (int i = 0; i < file_count; i++) {
        if (files[i].state == READY) { free(files[i].data); held -= files[i].held; }
        else if (files[i].state == BUSY) n = i + 1;
        if (files[i].state != BUSY) { files[i].data = NULL; files[i].state = GONE; }
    }
    file_count = n;                         // places do not move: the threads hold pointers to them
    pictures_drop();
}

static int sound_count, sound_first;

void preload_group(const char *group) {
    if (!main_thread || !apk_is_open()) return;
    char prefix[160];
    if (snprintf(prefix, sizeof(prefix), IMAGES "%s_", group) >= (int) sizeof(prefix)) return;
    const size_t n = strlen(prefix);
    take_lock();
    last_use = sceKernelGetProcessTimeWide();
    for (int i = 0; file_count < FILES; i++) {
        const apk_entry *e = apk_entry_at(i);
        if (!e) break;
        if (strncmp(e->name, prefix, n) || !e->usize) continue;
        const uint32_t h = hash_of(e->name + 7);
        int k = 0;
        while (k < file_count && !(files[k].entry == e && files[k].state != GONE)) k++;
        if (k == file_count) files[file_count++] = (File) { .hash = h, .entry = e, .state = TODO };
    }
    news();
    give_lock();
}

void preload_groups_end(void) {             // what was announced before and never used
    take_lock();
    files_drop();
    give_lock();
}

void preload_groups_keep(void) {
    take_lock();
    last_use = sceKernelGetProcessTimeWide();
    give_lock();
}

// Main thread: the game opens `name`.  Hands out the file if it is there.
static void *file_take(const char *name, unsigned *size) {
    if (!file_count) return NULL;
    const uint32_t h = hash_of(name);
    void *data = NULL;
    take_lock();
    for (int i = 0; i < file_count; i++) {
        File *const f = &files[i];
        if (f->hash != h || f->state == GONE || strcmp(file_name(f), name)) continue;
        last_use = sceKernelGetProcessTimeWide();
        WAIT_WHILE(f->state == BUSY)
        if (f->state == READY) {
            data = f->data;
            *size = f->size;
            held -= f->held;
            news();
        }
        f->data = NULL;                     // or too late: the game does it
        f->state = GONE;
        break;
    }
    give_lock();
    return data;
}

#if defined(DEBUG_SOLOADER) || defined(ABSPACE_TOUR)
void preload_state(void) {
#ifdef ABSPACE_TOUR
#define STATE_PRINT sceClibPrintf
#else
#define STATE_PRINT l_error
#endif
    const int got = sceKernelTryLockLwMutex(&lock, 1);
    if (got >= 0) give_lock();
    STATE_PRINT("preload: threads at %d and %d, lock %s, %d files, held %u, sounds %d of %d, on %d\n", stage[0], stage[1], got < 0 ? "taken" : "free", file_count, (unsigned) held, sound_first, sound_count, on);
    for (int i = 0; i < file_count; i++) if (files[i].state != GONE) STATE_PRINT("preload: %d %s state %d\n", i, file_name(&files[i]), files[i].state);
}
#endif

static File *file_next(void) {
    File *best = NULL;
    if (held < WORLD_AHEAD)
        for (File *f = files; f < files + file_count; f++) {
            if (f->state != TODO) continue;
            if (is_webp(file_name(f))) return f;
            if (!best) best = f;
        }
    return best;
}

// What the game has not asked for a while after the last file of the start will not be needed.
static void boot_end(void) {
    int left = 0;
    for (int i = 0; i < JOBS; i++) if (jobs[i].state == READY) { drop(&jobs[i]); left++; }
    on = false;
    pictures_drop();
    l_info("preload: finished; %d not asked for", left);
}

// ---- Sounds that are filled in later ---------------------------------------------------
typedef struct { Job *job; void *store; uint8_t *to; } Sound;
static Sound sounds[JOBS];
static void (*store_release)(void *);
#ifdef ABSPACE_CHECKS
static uint32_t sound_check[JOBS];
#endif

// Decodes one of them; false if there is none.  With the lock held.
static bool sound_next(void) {
    if (sound_first == sound_count) return false;
    int best = sound_first;
    for (int i = sound_first; i < sound_count; i++)
        if (strstr(boot_order[sounds[i].job - jobs], "Button")) { best = i; break; }
    const Sound s = sounds[best];
    memmove(&sounds[sound_first + 1], &sounds[sound_first], (best - sound_first) * sizeof(Sound));
    sound_first++;
    give_lock();
    const char *const name = boot_order[s.job - jobs];
    char path[300];
    snprintf(path, sizeof(path), "assets/%s", name);
    const apk_entry *const e = apk_find(path);
    uint8_t *const file = e ? malloc(e->usize) : NULL;
    unsigned size = 0;
    uint8_t *const pcm = file && apk_extract(e, file, false) ? decode_all(file, e->usize, &size) : NULL;
    if (pcm && size == s.job->known[3]) memcpy(s.to, pcm, size);
    else l_warn("preload: %s stays silent (%u bytes, not %u)", name, size, (unsigned) s.job->known[3]);
#ifdef ABSPACE_CHECKS
    static unsigned good, bad;
    if (pcm && crc32(0, s.to, size) == sound_check[s.job - jobs]) good++; else bad++;
    if (bad || good % 100 == 0) l_info("LATETEST good %u bad %u", good, bad);
#endif
    free(pcm);
    free(file);
    store_release(s.store);
    take_lock();
    return true;
}

static void files_work(bool tidy) {             // the threads, for good; with the lock held
    for (;;) {
        File *const f = file_next();
        if (f) {
            f->state = BUSY;
            give_lock();
            unsigned size = 0, more = 0;
            STAGE(3);
            void *data = asset_make(file_name(f), &size);
            STAGE(4);
            if (data && is_webp(file_name(f))) more = picture_prepare(data, size);
            STAGE(6);
            take_lock();
            STAGE(7);
            f->data = data;
            f->size = size;
            f->held = data ? size + more : 0;
            f->state = data ? READY : GONE;
            held += f->held;
            news();
        } else if (sound_next()) {
        } else if (tidy && (file_count || on)) {        // what is not asked for soon will not be
            const uint64_t now = sceKernelGetProcessTimeWide();
            if (on && now - seen_at > 20 * 1000 * 1000) boot_end();
            if (file_count && now - last_use > FORGET) files_drop();
            give_lock();
            STAGE(8);
            sceKernelDelayThread(10 * 1000);
            STAGE(9);
            take_lock();
        } else { STAGE(10); wait_news(); STAGE(11); }
    }
}

static void *worker(void *cpu) {                
    sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), (int) (intptr_t) cpu);
    sceKernelChangeThreadPriority(sceKernelGetThreadId(), 0x10000100 + 5);
    take_lock();
    for (;;) {
        while (next_job < JOBS && jobs[next_job].state != TODO) next_job++;
        if (next_job >= JOBS) break;
        if (waiting > AHEAD) { if (!sound_next()) wait_news(); continue; }
        Job *j = &jobs[next_job++];
        j->state = BUSY;
        give_lock();
        prepare(j, boot_order[j - jobs]);
        take_lock();
        j->state = j->data || j->file ? READY : GONE;
        if (j->data) waiting += j->size;
        news();
    }
#if defined(DEBUG_SOLOADER) || defined(ABSPACE_TOUR)
    static int numbers;
    thread_number = numbers++;
#endif
    static bool last;
    const bool tidy = last;
    last = true;
    files_work(tidy);
    return NULL;
}

// The next job for this name, waiting for it if need be.  Called with the lock held.
static Job *claim(const char *name, bool pcm) {
    const uint32_t h = hash_of(name);
    for (int i = 0; i < JOBS; i++) {
        Job *j = &jobs[i];
        if (j->hash != h || j->state == GONE || j->pcm != pcm || strcmp(boot_order[i], name)) continue;
        if (i > seen) {
            seen = i;
            seen_at = sceKernelGetProcessTimeWide();
            for (int k = 0; k < i - STALE; k++) if (jobs[k].state == READY) drop(&jobs[k]);
            news();
        }
        if (j->state == TODO) { j->state = GONE; return NULL; }     // too late, the game does it
        WAIT_WHILE(j->state == BUSY)
        return j->state == READY ? j : NULL;
    }
    return NULL;
}

static void *boot_take(const char *name, unsigned *size);

void *preload_take(const char *name, unsigned *size) {
    void *data = on ? boot_take(name, size) : NULL;
    if (!data && main_thread && sceKernelGetThreadId() == main_thread) data = file_take(name, size);
    return data;
}

static void *boot_take(const char *name, unsigned *size) {
    void *data = NULL;
    take_lock();
    if (is_mp3(name)) {                         // only the file; its sound follows in read_sound()
        const uint32_t h = hash_of(name);
        for (int i = 0; i < JOBS && !data; i++) {
            Job *j = &jobs[i];
            if (j->hash != h || j->state == GONE || !j->pcm || strcmp(boot_order[i], name)) continue;
            WAIT_WHILE(j->state == BUSY)
            data = j->file;
            *size = j->file_size;
            j->file = NULL;
            break;
        }
        give_lock();
        return data;
    }
    Job *j = claim(name, false);
    if (j) {
        data = j->data;
        *size = j->size;
        j->data = NULL;
        j->state = GONE;
        waiting -= j->size;
        news();
    }
    give_lock();
    return data;
}

// ---- The reader -----------------------------------------------------------------------
typedef struct Stream { const struct StreamCalls *f; } Stream;
typedef struct StreamCalls {
    void *a, *b;
    int (*read)(Stream *, void *, int);
    void *c;
    void (*seek)(Stream *, int64_t, int whence);
    int (*tell)(Stream *);
} StreamCalls;
typedef struct Reader { void *a, *b; Stream *in; int c, d; int channels, rate, e, f, bits, g, h; void *mpg; } Reader;
_Static_assert(__builtin_offsetof(Reader, channels) == 20 && __builtin_offsetof(Reader, bits) == 36 &&
               __builtin_offsetof(Reader, mpg) == 48, "Reader");

static char last_mp3[256];

void preload_opened(const char *name) {
    if (sceKernelGetThreadId() != main_thread) return;
    if (is_mp3(name)) strncpy(last_mp3, name, sizeof(last_mp3) - 1);
    else PRELOAD_TRACE(name);
}

static bool same_file(Reader *r, const Job *j) {
    uint8_t b[64];
    const int was = r->in->f->tell(r->in);
    r->in->f->seek(r->in, probe_at(j->file_size), 0);
    const int n = r->in->f->read(r->in, b, sizeof(b));
    r->in->f->seek(r->in, was, 0);
    return n == sizeof(b) && memcmp(b, j->probe, sizeof(b)) == 0;
}

static int read_plain(Reader *r, uint8_t *out, int offset, int size) {
    uint8_t in[FEED];
    int input = 0;
    size_t done = 0;
    const int at = mpg.tell(r->mpg), want = offset / (r->channels * (r->bits >> 3));
    if (at != want) {
        for (;;) {
            int got = mpg.feedseek(r->mpg, want, 0, &input);
            if (got == want || got == 0) break;
            int n = r->in->f->read(r->in, in, FEED);
            mpg.feed(r->mpg, in, n);
        }
        r->in->f->seek(r->in, input, 0);
    }
    int total = 0;
    int e = mpg.decode(r->mpg, NULL, 0, out, size, &done);
    total += done;
    while (e == NEED_MORE) {
        int n = r->in->f->read(r->in, in, FEED);
        if (!n) break;
        e = mpg.decode(r->mpg, in, n, out + total, size - total, &done);
        total += done;
    }
    return total;
}

// The game asks for the length of a sound, reads it whole, and makes an object of it that
// copies the data: these are the three places.
static Job *later;

static int sound_length(Reader *r) {
    later = NULL;
    if (!on || r->c != 13 || !last_mp3[0] || sceKernelGetThreadId() != main_thread) return r->g;
    const uint32_t h = hash_of(last_mp3);
    for (int i = 0; i < JOBS; i++) {
        Job *const j = &jobs[i];
        if (!j->known || j->hash != h || strcmp(boot_order[i], last_mp3)) continue;
        const int was = r->in->f->tell(r->in);
        r->in->f->seek(r->in, 0, 2);
        const uint32_t size = r->in->f->tell(r->in);
        uint8_t b[64];
        r->in->f->seek(r->in, probe_at(size), 0);
        const bool same = size == j->known[1] && r->in->f->read(r->in, b, sizeof(b)) == sizeof(b) && hash_bytes(b) == j->known[2];
        r->in->f->seek(r->in, was, 0);
        if (same) later = j;
        break;
    }
    return later ? (int) later->known[3] : r->g;
}

static void *(*sound_make)(void **object, const void *data, unsigned size, const void *format);

static void *sound_made(void **object, const void *data, unsigned size, const void *format) {
    void *const result = sound_make(object, data, size, format);
    Job *const j = later;
    later = NULL;
    if (j && size == j->known[3]) {
        uint8_t *const store = object[2];
        __atomic_add_fetch(*(int **) (store + 4), 1, __ATOMIC_SEQ_CST);     // ours until it is filled in
        take_lock();
        sounds[sound_count++] = (Sound) { j, store, *(uint8_t **) (store + 16) };
        news();
        give_lock();
    }
    return result;
}

static int read_sound(Reader *r, uint8_t *out, int offset, int size) {
    if (later && offset == 0 && size == (int) later->known[3] && sceKernelGetThreadId() == main_thread) {
        PRELOAD_TRACE(last_mp3);
        take_lock();
        claim(last_mp3, true);                  // tells how far the game is
        news();
        if (sound_count == JOBS) later = NULL;
        give_lock();
        last_mp3[0] = 0;
#ifdef ABSPACE_CHECKS
        if (later) {
            uint8_t *b = malloc(size);
            sound_check[later - jobs] = b && read_plain(r, b, 0, size) == size ? crc32(0, b, size) : 0;
            free(b);
        }
#endif
        if (later) return size;                 // the game has cleared the buffer
    }
    later = NULL;
    static Reader *current;                     // the sound being handed out; main thread only
    static Job *sound;
    static uint8_t *data;
    static unsigned length;
    if (sceKernelGetThreadId() != main_thread) return read_plain(r, out, offset, size);
    if (offset == 0 && last_mp3[0]) {
        PRELOAD_TRACE(last_mp3);
        free(data);
        data = NULL;
        current = NULL;
        take_lock();
        sound = claim(last_mp3, true);
        if (sound) {
            data = sound->data;
            length = sound->size;
            waiting -= length;
            sound->data = NULL;
            free(sound->file);
            sound->file = NULL;
            sound->state = GONE;
            news();
        }
        give_lock();
        last_mp3[0] = 0;
        if (data && !same_file(r, sound)) {
            l_warn("preload: another sound than expected");
            free(data);
            data = NULL;
        }
        if (data) current = r;
    }
    if (!data || r != current) return read_plain(r, out, offset, size);
#ifdef ABSPACE_CHECKS                     // test build: is it what the game would have made?
    {
        static unsigned good, bad;
        uint8_t *b = malloc(size);
        int n = b ? read_plain(r, b, offset, size) : 0;
        int m = (int) (length - offset) < size ? (int) (length - offset) : size;
        if (n == m && !memcmp(b, data + offset, n)) good++; else bad++;
        free(b);
        if (bad || good % 100 == 0) l_info("SOUNDTEST good %u bad %u", good, bad);
    }
#endif
    if (offset < 0 || (unsigned) offset > length) return 0;
    int n = length - offset < (unsigned) size ? (int) (length - offset) : size;
    memcpy(out, data + offset, n);
    if (n < size || (unsigned) (offset + n) == length) {        // the last piece
        if (n < size) { free(data); data = NULL; current = NULL; }
    }
    return n;
}

void preload_install(so_module *mod) {
    const uintptr_t b = mod->text_base;
    static const uint32_t expect[4] = { 0xe92d47f0, 0xe1a06003, 0xe59f9168, 0xe24dde81 };
    if (mod->text_size < 0x4b0000 || memcmp((void *) (b + 0x308430), expect, sizeof(expect))) {
        l_warn("preload: unknown code; keeping it");
        return;
    }
    static const uint32_t webp[4] = { 0xe92d4ff0, 0xe2525000, 0xe24ddf9b, 0xe1a04000 };
    uint32_t *const decode = (uint32_t *) (b + 0x436e1c), *old;
    if (!memcmp(decode, webp, sizeof(webp)) && (old = (uint32_t *) so_alloc_code(mod, 16))) {
        const uint32_t go_on[4] = { webp[0], webp[1], 0xe51ff004u, (uint32_t) (decode + 2) };
        so_write(old, go_on, sizeof(go_on));
        webp_decode = (void *) old;
        const uint32_t jump[2] = { 0xe51ff004u, (uint32_t) (uintptr_t) webp_decode_c };
        so_write(decode, jump, sizeof(jump));
    } else l_warn("preload: unknown WebPDecode; keeping it");
    mpg.init = (void *) (b + 0x4ac134);
    mpg.create = (void *) (b + 0x4ac170);
    mpg.open_feed = (void *) (b + 0x4ace28);
    mpg.feed = (void *) (b + 0x4add04);
    mpg.decode = (void *) (b + 0x4add68);
    mpg.format = (void *) (b + 0x4ae3a8);
    mpg.tell = (void *) (b + 0x4ae4a4);
    mpg.feedseek = (void *) (b + 0x4aee40);
    mpg.destroy = (void *) (b + 0x4afce4);
    hook_addr(b + 0x308430, (uintptr_t) read_sound);
    static const uint32_t calls[3][2] = { { 0x290544, 0xeb01d83c }, { 0x290554, 0xeb01d838 }, { 0x2905c4, 0xeb01d36a } };
    uint32_t *const far = (uint32_t *) so_alloc_code(mod, 16);
    if (far && *(uint32_t *) (b + calls[0][0]) == calls[0][1] && *(uint32_t *) (b + calls[1][0]) == calls[1][1] && *(uint32_t *) (b + calls[2][0]) == calls[2][1]) {
        sound_make = (void *) (b + 0x305374);
        store_release = (void *) (b + 0x3b132c);
        const uint32_t to[4] = { 0xe51ff004u, (uint32_t) (uintptr_t) sound_length, 0xe51ff004u, (uint32_t) (uintptr_t) sound_made };
        so_write(far, to, sizeof(to));
        for (int i = 0; i < 3; i++) {
            const uint32_t from = b + calls[i][0], call = 0xeb000000u | ((((uint32_t) (far + (i == 2 ? 2 : 0)) - from - 8) >> 2) & 0xffffff);
            so_write((void *) from, &call, 4);
        }
        for (int i = 1; i < JOBS; i++) {
            if (!is_mp3(boot_order[i])) continue;
            const uint32_t h = hash_of(boot_order[i]);
            for (unsigned k = 0; k < sizeof(sound_sizes) / sizeof(*sound_sizes); k++)
                if (sound_sizes[k][0] == h && h) { jobs[i].known = sound_sizes[k]; break; }
        }
    } else l_warn("preload: sounds are loaded the ordinary way");
    l_success("preload: sound reader replaced");
}

void preload_start(void) {
    main_thread = sceKernelGetThreadId();
    if (!mpg.init || JOBS < 2 || !apk_is_open()) return;
    mpg.init();                                 // fills its tables; the game's own call finds them done
    for (int i = 0; i < JOBS; i++) {
        jobs[i].hash = hash_of(boot_order[i]);
        jobs[i].pcm = is_mp3(boot_order[i]);
    }
    seen = -1;
    on = true;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 256 * 1024);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    for (int i = 0; i < 2; i++) {
        pthread_t t;
        pthread_create(&t, &a, worker, (void *) (intptr_t) (i ? SCE_KERNEL_CPU_MASK_USER_2 : SCE_KERNEL_CPU_MASK_USER_1));
    }
    pthread_attr_destroy(&a);
}
