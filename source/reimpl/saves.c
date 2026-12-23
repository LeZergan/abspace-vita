#include "reimpl/saves.h"
#include "utils/logger.h"

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/threadmgr.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct { uint8_t *data; size_t size, room; int refs; } Blob;
// Starts like Android's FILE: the game was built with macros that read it directly.
typedef struct { void *p; int r, w; int16_t flags, fd; bool used, writing; Blob *blob; size_t at; char path[256]; } MemFile;
_Static_assert(offsetof(MemFile, flags) == 12 && offsetof(MemFile, fd) == 14, "FILE");
typedef struct { Blob *blob; bool busy; char path[256]; } Entry;

enum { OPEN = 8, CLOSED = 8, QUEUE = 16, FIRST_FD = 0x7e00, AT_EOF = 0x20 };
static MemFile files[OPEN];
static Entry closed[CLOSED];                // written and closed, not renamed yet
static Entry queue[QUEUE];                  // to be written, the oldest first
static int queued;
static SceUID mutex = -1, work = -1;

static void lock(void) { sceKernelLockMutex(mutex, 1, NULL); }
static void unlock(void) { sceKernelUnlockMutex(mutex, 1); }

static void blob_drop(Blob *b) {
    if (b && --b->refs == 0) { free(b->data); free(b); }
}

static bool ends_in_tmp(const char *path) {
    const size_t n = strlen(path);
    return n > 4 && n < 250 && !strcmp(path + n - 4, ".tmp") && !strncmp(path, "ux0:data/abspace/", 17);
}

static bool put(const char *path, const Blob *b) {
    const SceUID fd = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    if (fd < 0) return false;
    size_t at = 0;
    while (at < b->size) {
        const int n = sceIoWrite(fd, b->data + at, b->size - at);
        if (n <= 0) break;
        at += n;
    }
    bool good = at == b->size;
    if (good && sceIoSyncByFd(fd, 0) < 0 && sceIoSync("ux0:", 0) < 0) good = false;
    return sceIoClose(fd) >= 0 && good;
}

static bool replace(const char *path, const Blob *b) {
    char tmp[264];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    if (!put(tmp, b)) return false;             // the old file stays
    if (sceIoRename(tmp, path) >= 0) return true;
    sceIoRemove(path);                          // a Vita does not replace files, unlike Android
    return sceIoRename(tmp, path) >= 0;
}

static int writer(SceSize size, void *arg) {
    (void) size; (void) arg;
    for (;;) {
        sceKernelWaitSema(work, 1, NULL);
        lock();
        if (!queued) { unlock(); continue; }
        queue[0].busy = true;                   // stays first, so that it can still be read
        Blob *b = queue[0].blob;
        char path[256];
        strcpy(path, queue[0].path);
        unlock();
        bool good = replace(path, b);
        if (!good) { sceKernelDelayThread(200 * 1000); good = replace(path, b); }
        if (!good) l_error("saves: could not write %s (%u bytes)", path, (unsigned) b->size);
        else l_debug("saves: wrote %s (%u bytes)", path, (unsigned) b->size);
        lock();
        blob_drop(b);
        memmove(queue, queue + 1, --queued * sizeof(Entry));
        unlock();
    }
    return 0;
}

void saves_init(void) {
    mutex = sceKernelCreateMutex("saves", 0, 0, NULL);
    work = sceKernelCreateSema("saves", 0, 0, 1 << 20, NULL);
    const SceUID t = sceKernelCreateThread("saves", writer, 0x10000100 + 10, 32 * 1024, 0,
                                           SCE_KERNEL_CPU_MASK_USER_1 | SCE_KERNEL_CPU_MASK_USER_2, NULL);
    if (mutex < 0 || work < 0 || t < 0 || sceKernelStartThread(t, 0, NULL) < 0) {
        l_warn("saves: no thread; writing directly");
        mutex = -1;
    }
}

static Entry *closed_find(const char *path) {
    for (Entry *e = closed; e < closed + CLOSED; e++) if (e->blob && !strcmp(e->path, path)) return e;
    return NULL;
}

static bool is_queued(const char *path) {       // any at all without a path
    for (int i = 0; i < queued; i++) if (!path || !strcmp(queue[i].path, path)) return true;
    return false;
}

static void wait_for(const char *path) {
    for (;;) {
        lock();
        const bool there = is_queued(path);
        unlock();
        if (!there) return;
        sceKernelDelayThread(1000);
    }
}

void saves_finish(void) { if (mutex >= 0) wait_for(NULL); }

void saves_settle(const char *path) {
    if (mutex < 0 || !path) return;
    lock();
    Entry *const e = closed_find(path);
    Blob *const b = e ? e->blob : NULL;
    if (e) e->blob = NULL;
    unlock();
    if (b) {
        if (!put(path, b)) l_error("saves: could not write %s", path);
        lock();
        blob_drop(b);
        unlock();
    }
    wait_for(path);
}

void saves_folder(const char *path) {
    if (mutex < 0 || !path) return;
    const size_t n = strlen(path);
    for (;;) {
        char missing[256] = "";
        lock();
        for (int i = 0; i < queued && !missing[0]; i++) {
            SceIoStat st;
            if (!strncmp(queue[i].path, path, n) && sceIoGetstat(queue[i].path, &st) < 0) strcpy(missing, queue[i].path);
        }
        unlock();
        if (!missing[0]) return;
        wait_for(missing);
    }
}

long saves_size(const char *path) {
    long size = -1;
    if (mutex < 0) return size;
    lock();
    for (int i = 0; i < queued; i++) if (!strcmp(queue[i].path, path)) size = queue[i].blob->size;
    unlock();
    return size;
}

FILE *saves_open(const char *path, const char *mode) {
    if (mutex < 0) return NULL;
    const bool writing = mode[0] == 'w' && !strchr(mode, '+') && ends_in_tmp(path);
    if (!writing && (mode[0] != 'r' || strchr(mode, '+'))) { saves_settle(path); return NULL; }
    Blob *b = NULL;
    MemFile *f = files;
    lock();
    while (f < files + OPEN && f->used) f++;
    if (f == files + OPEN) { unlock(); saves_settle(path); return NULL; }
    if (writing) {
        Entry *const old = closed_find(path);
        if (old) { blob_drop(old->blob); old->blob = NULL; }
        if ((b = calloc(1, sizeof(*b)))) b->refs = 1;
    } else {
        const Entry *const e = closed_find(path);
        if (e) b = e->blob;
        for (int i = 0; i < queued; i++) if (!strcmp(queue[i].path, path)) b = queue[i].blob;     // the newest
        if (b) b->refs++;
    }
    if (b) {
        *f = (MemFile) { .fd = saves_fileno((FILE *) f), .used = true, .writing = writing, .blob = b };
        strcpy(f->path, path);
    }
    unlock();
    return b ? (FILE *) f : NULL;
}

bool saves_is(const FILE *f) { return (uintptr_t) f - (uintptr_t) files < sizeof(files); }
bool saves_is_fd(int fd) { return fd >= FIRST_FD && fd < FIRST_FD + OPEN; }
long saves_fd_size(int fd) { return files[fd - FIRST_FD].used ? (long) files[fd - FIRST_FD].blob->size : 0; }
int saves_fileno(FILE *f) { return FIRST_FD + (int) ((MemFile *) f - files); }

int saves_close(FILE *file) {
    MemFile *const f = (MemFile *) file;
    Blob *direct = NULL;
    lock();
    if (f->writing) {
        Entry *e = closed;
        while (e < closed + CLOSED && e->blob) e++;
        if (e < closed + CLOSED) { e->blob = f->blob; strcpy(e->path, f->path); }
        else direct = f->blob;
    } else blob_drop(f->blob);
    char path[256];
    strcpy(path, f->path);
    f->used = false;
    unlock();
    if (!direct) return 0;
    const bool good = put(path, direct);
    lock();
    blob_drop(direct);
    unlock();
    return good ? 0 : EOF;
}

// Left over from the online services: usage statistics and certificates.
static bool is_unused(const char *path) {
    const char *name = strrchr(path, '/');
    return name && (!strcmp(name, "/bi_data.lua") || !strcmp(name, "/cacert.pem"));
}

bool saves_rename(const char *from, const char *to) {
    if (mutex < 0) return false;
    lock();
    Entry *const e = closed_find(from);
    if (e && is_unused(to)) {
        blob_drop(e->blob);
        e->blob = NULL;
        unlock();
        return true;
    }
    if (!e || strlen(to) > 250) { unlock(); saves_settle(from); saves_settle(to); return false; }
    Blob *const b = e->blob;
    e->blob = NULL;
    for (int i = 0; i < queued; i++)
        if (!queue[i].busy && !strcmp(queue[i].path, to)) {     // not begun yet: only the newest counts
            blob_drop(queue[i].blob);
            queue[i].blob = b;
            unlock();
            return true;
        }
    while (queued == QUEUE) { unlock(); sceKernelDelayThread(1000); lock(); }
    queue[queued] = (Entry) { .blob = b };
    strcpy(queue[queued++].path, to);
    unlock();
    sceKernelSignalSema(work, 1);
    return true;
}

size_t saves_read(void *to, size_t size, size_t count, FILE *file) {
    MemFile *const f = (MemFile *) file;
    if (!size || !count) return 0;
    const size_t left = f->at < f->blob->size ? f->blob->size - f->at : 0, want = size * count, n = want < left ? want : left;
    memcpy(to, f->blob->data + f->at, n);
    f->at += n;
    if (n < want) f->flags |= AT_EOF;
    return n / size;
}

size_t saves_write(const void *from, size_t size, size_t count, FILE *file) {
    MemFile *const f = (MemFile *) file;
    Blob *const b = f->blob;
    const size_t n = size * count, end = f->at + n;
    if (!f->writing || !n) return 0;
    if (end > b->room) {
        const size_t room = end + end / 2 + 1024;
        uint8_t *more = realloc(b->data, room);
        if (!more) return 0;
        b->data = more;
        b->room = room;
    }
    if (f->at > b->size) memset(b->data + b->size, 0, f->at - b->size);
    memcpy(b->data + f->at, from, n);
    f->at = end;
    if (end > b->size) b->size = end;
    return count;
}

int saves_seek(FILE *file, long offset, int whence) {
    MemFile *const f = (MemFile *) file;
    const long to = offset + (whence == SEEK_SET ? 0 : whence == SEEK_CUR ? (long) f->at : (long) f->blob->size);
    if (to < 0) return -1;
    f->at = to;
    f->flags &= ~AT_EOF;
    return 0;
}

long saves_tell(FILE *f) { return ((MemFile *) f)->at; }
int saves_eof(FILE *f) { return ((MemFile *) f)->flags & AT_EOF; }

int saves_getc(FILE *f) {
    uint8_t c;
    return saves_read(&c, 1, 1, f) ? c : EOF;
}

char *saves_gets(char *to, int n, FILE *f) {
    int i = 0, c = 0;
    while (i < n - 1 && c != '\n' && (c = saves_getc(f)) != EOF) to[i++] = c;
    if (!i) return NULL;
    to[i] = 0;
    return to;
}
