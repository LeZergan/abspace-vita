#include "reimpl/compat_extra.h"
#include "reimpl/pthr.h"
#include "lookup.h"
#include "utils/logger.h"
#include "utils/stats.h"

#include <errno.h>
#include <stdbool.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <ctype.h>
#include <signal.h>
#include <malloc.h>
#include <so_util/so_util.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>

extern so_module so_mod;

// Guest memory comes from dlmalloc rather than newlib's allocator.  The
// latter's arena state ran away inside the supplied Vita3K during network
// startup, while dlmalloc has a mature boundary-tag/binning implementation
// and is built with locking for our worker threads.
extern size_t dlmalloc_footprint(void);
extern void *dlmalloc(size_t);
extern void dlfree(void *);
extern void *dlcalloc(size_t, size_t);
extern void *dlrealloc(void *, size_t);
extern void *dlmemalign(size_t, size_t);

// Dedicated, contiguous guest heap.  It MUST NOT share sbrk with newlib's
// allocator: both allocators assume they own the break and would overwrite
// each other's top chunks.  This is ordinary USER_RW memory outside the
// wrapper's newlib heap; see the memory budget in main.c.
#define GUEST_ARENA_BYTES (128u * 1024u * 1024u)
static uint8_t *g_guest_arena;
static size_t g_guest_arena_used;
static SceUID g_guest_arena_uid = -1;

static bool guest_arena_init(void) {
    if (g_guest_arena) return true;
    SceUID uid = sceKernelAllocMemBlock("guest_arena", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW,
                                        GUEST_ARENA_BYTES, NULL);
    if (uid < 0) {
        l_fatal("could not reserve %u-byte guest arena: 0x%x", GUEST_ARENA_BYTES, uid);
        return false;
    }
    void *base = NULL;
    if (sceKernelGetMemBlockBase(uid, &base) < 0 || !base) {
        l_fatal("could not map guest arena base");
        sceKernelFreeMemBlock(uid);
        return false;
    }
    g_guest_arena_uid = uid;
    g_guest_arena = (uint8_t*) base;
    g_guest_arena_used = 0;
    l_info("guest dlmalloc arena: %p, %u bytes", base, GUEST_ARENA_BYTES);
    return true;
}

void *abspace_dl_morecore(ptrdiff_t increment) {
    if (!guest_arena_init()) return (void*) -1;
    if (increment == 0) return g_guest_arena + g_guest_arena_used;
    if (increment > 0) {
        size_t n = (size_t) increment;
        if (n > GUEST_ARENA_BYTES - g_guest_arena_used) return (void*) -1;
        uint8_t *old = g_guest_arena + g_guest_arena_used;
        g_guest_arena_used += n;
        return old;
    }
    size_t n = (size_t)(-increment);
    if (n > g_guest_arena_used) return (void*) -1;
    g_guest_arena_used -= n;
    return g_guest_arena + g_guest_arena_used;
}

void abspace_dl_usage_error(void *pointer) {
    l_error("dlmalloc rejected an invalid free/realloc pointer=%p (caller2=%p); ignoring for diagnosis",
            pointer, __builtin_return_address(1));
}

void abspace_dl_corruption_error(void *state) {
    l_error("dlmalloc heap corruption detected (state=%p, caller2=%p)", state,
            __builtin_return_address(1));
    abort();
}


#define AB_FNM_NOMATCH 1
#define AB_FNM_NOESCAPE 0x01
#define AB_FNM_PATHNAME 0x02
#define AB_FNM_PERIOD 0x04
#define AB_FNM_LEADING_DIR 0x08
#define AB_FNM_CASEFOLD 0x10

static int fn_eq(int flags, unsigned char a, unsigned char b) {
    if (flags & AB_FNM_CASEFOLD) {
        a = (unsigned char) tolower(a);
        b = (unsigned char) tolower(b);
    }
    return a == b;
}

static int fn_match_class(const char** pp, unsigned char ch, int flags) {
    const char* p = *pp + 1; // after '['
    int negate = 0;
    if (*p == '!' || *p == '^') { negate = 1; p++; }
    int matched = 0;
    int first = 1;
    while (*p && (*p != ']' || first)) {
        unsigned char lo;
        first = 0;
        if (*p == '\\' && !(flags & AB_FNM_NOESCAPE) && p[1]) p++;
        lo = (unsigned char) *p++;
        if (*p == '-' && p[1] && p[1] != ']') {
            p++;
            if (*p == '\\' && !(flags & AB_FNM_NOESCAPE) && p[1]) p++;
            unsigned char hi = (unsigned char) *p++;
            unsigned char c = ch;
            if (flags & AB_FNM_CASEFOLD) {
                lo = (unsigned char) tolower(lo);
                hi = (unsigned char) tolower(hi);
                c = (unsigned char) tolower(c);
            }
            if (c >= lo && c <= hi) matched = 1;
        } else {
            if (fn_eq(flags, lo, ch)) matched = 1;
        }
    }
    if (*p == ']') p++;
    *pp = p;
    return negate ? !matched : matched;
}

static int fn_match_impl(const char* p, const char* s, int flags, int at_start) {
    while (*p) {
        if (*p == '*') {
            while (*p == '*') p++;
            if (!*p) {
                if (flags & AB_FNM_PATHNAME) return strchr(s, '/') == NULL;
                return 1;
            }
            for (const char* t = s; ; t++) {
                if (fn_match_impl(p, t, flags, 0) == 0) return 0;
                if (!*t || ((flags & AB_FNM_PATHNAME) && *t == '/')) break;
            }
            return AB_FNM_NOMATCH;
        }
        if (!*s) return AB_FNM_NOMATCH;
        if (*p == '?' || *p == '[') {
            if ((flags & AB_FNM_PATHNAME) && *s == '/') return AB_FNM_NOMATCH;
            if ((flags & AB_FNM_PERIOD) && *s == '.' && at_start) return AB_FNM_NOMATCH;
            if (*p == '[') {
                if (!fn_match_class(&p, (unsigned char) *s, flags)) return AB_FNM_NOMATCH;
            } else {
                p++;
            }
            s++;
            at_start = (flags & AB_FNM_PATHNAME) ? (*s == '/') : (*s == '/');
            continue;
        }
        if (*p == '\\' && !(flags & AB_FNM_NOESCAPE) && p[1]) p++;
        if (!fn_eq(flags, (unsigned char) *p, (unsigned char) *s)) return AB_FNM_NOMATCH;
        p++;
        s++;
        at_start = ((flags & AB_FNM_PATHNAME) && *s == '/');
    }
    if (flags & AB_FNM_LEADING_DIR) return *s == '/' || !*s ? 0 : AB_FNM_NOMATCH;
    return !*s ? 0 : AB_FNM_NOMATCH;
}

int abspace_fnmatch(const char *pattern, const char *string, int flags) {
    if (!pattern || !string) return AB_FNM_NOMATCH;
    return fn_match_impl(pattern, string, flags, 1);
}

unsigned long abspace_getauxval(unsigned long type) {
    // The engine uses this only for optional CPU capability probes.  Returning
    // zero asks the generic paths; our guest is ARMv7+VFPv3+NEON regardless.
    (void) type;
    return 0;
}

int abspace_sigprocmask(int how, const void *set, void *oldset) {
    (void) how;
    if (oldset) memset(oldset, 0, 4);
    (void) set;
    return 0;
}

int abspace_sigaction(int signum, const void *act, void *oldact) {
    // Guest bionic struct sigaction differs from newlib's layout. Fusion's
    // only observed registration is SIGPIPE(13) suppression; honour that
    // semantically without passing a foreign struct to the host libc.
    (void) act;
    if (oldact) memset(oldact, 0, 20); // bionic sigaction_t is 20 bytes on ARM
    if (signum == SIGPIPE) signal(SIGPIPE, SIG_IGN);
    l_debug("sigaction(%d) handled compatibly", signum);
    return 0;
}

void *abspace_getpwuid(unsigned int uid) {
    // Vita has no passwd database.  libc's fallback behaviour is NULL; do not
    // manufacture a home directory for save placement.
    (void) uid;
    return NULL;
}

// Android bionic's 32-bit ARM statfs layout (60 bytes).
typedef struct {
    unsigned long f_type;
    unsigned long f_bsize;
    unsigned long f_blocks;
    unsigned long f_bfree;
    unsigned long f_bavail;
    unsigned long f_files;
    unsigned long f_ffree;
    unsigned long f_fsid[2];
    unsigned long f_namelen;
    unsigned long f_frsize;
    unsigned long f_flags;
    unsigned long f_spare[4];
} abspace_statfs_t;

int abspace_statfs(const char *path, void *buf) {
    if (!buf) {
        errno = EFAULT;
        return -1;
    }
    struct statvfs vfs;
    if (!path || statvfs(path, &vfs) != 0) {
        return -1;
    }
    abspace_statfs_t* out = (abspace_statfs_t*) buf;
    memset(out, 0, sizeof(*out));
    out->f_bsize = (unsigned long) vfs.f_bsize;
    out->f_frsize = (unsigned long) vfs.f_frsize;
    out->f_blocks = (unsigned long) vfs.f_blocks;
    out->f_bfree = (unsigned long) vfs.f_bfree;
    out->f_bavail = (unsigned long) vfs.f_bavail;
    out->f_files = (unsigned long) vfs.f_files;
    out->f_ffree = (unsigned long) vfs.f_ffree;
    out->f_namelen = (unsigned long) vfs.f_namemax;
    // SCE filesystems report an opaque type; vfat is the closest useful value
    // for exFAT/FAT-backed ux0 storage and is what Fusion expects for a memory card.
    out->f_type = 0x4d44;
    return 0;
}

ssize_t abspace_writev(int fd, const void *iov_ptr, int iovcnt) {
    if (!iov_ptr || iovcnt < 0) {
        errno = EINVAL;
        return -1;
    }
    typedef struct {
        void* iov_base;
        size_t iov_len;
    } abspace_iovec_t;
    const abspace_iovec_t* iov = (const abspace_iovec_t*) iov_ptr;
    ssize_t total = 0;
    for (int i = 0; i < iovcnt; i++) {
        if (iov[i].iov_len == 0) continue;
        ssize_t n = write(fd, iov[i].iov_base, iov[i].iov_len);
        if (n < 0) return total > 0 ? total : -1;
        total += n;
        if ((size_t) n < iov[i].iov_len) break;
    }
    return total;
}

// Guest pthread_rwlock_t is a Bionic object and must never be overlaid with
// newlib's host pthread_rwlock_t.  Keep an address-keyed host object registry.
#define RW_TABLE_SIZE 128
typedef struct {
    void* guest;
    pthread_rwlock_t* host;
} rw_entry_t;

static rw_entry_t rw_table[RW_TABLE_SIZE];
static pthread_mutex_t rw_table_lock = PTHREAD_MUTEX_INITIALIZER;

static rw_entry_t* rw_find_locked(const void* guest) {
    for (int i = 0; i < RW_TABLE_SIZE; i++) {
        if (rw_table[i].guest == guest) return &rw_table[i];
    }
    return NULL;
}

static int rw_get_or_create(void* guest, pthread_rwlock_t** out) {
    if (!guest) return EINVAL;
    pthread_mutex_lock(&rw_table_lock);
    rw_entry_t* e = rw_find_locked(guest);
    if (!e) {
        for (int i = 0; i < RW_TABLE_SIZE; i++) {
            if (!rw_table[i].guest) {
                pthread_rwlock_t* rw = (pthread_rwlock_t*) calloc(1, sizeof(*rw));
                if (!rw) {
                    pthread_mutex_unlock(&rw_table_lock);
                    return ENOMEM;
                }
                int rc = pthread_rwlock_init(rw, NULL);
                if (rc != 0) {
                    free(rw);
                    pthread_mutex_unlock(&rw_table_lock);
                    return rc;
                }
                rw_table[i].guest = guest;
                rw_table[i].host = rw;
                e = &rw_table[i];
                break;
            }
        }
    }
    int rc = e ? 0 : ENOMEM;
    if (e) *out = e->host;
    pthread_mutex_unlock(&rw_table_lock);
    return rc;
}

int abspace_rwlock_init(void* rwlock) {
    pthread_rwlock_t* rw = NULL;
    return rw_get_or_create(rwlock, &rw);
}

int abspace_rwlock_destroy(void* rwlock) {
    if (!rwlock) return EINVAL;
    pthread_mutex_lock(&rw_table_lock);
    rw_entry_t* e = rw_find_locked(rwlock);
    int rc = 0;
    if (e) {
        rc = pthread_rwlock_destroy(e->host);
        free(e->host);
        e->guest = NULL;
        e->host = NULL;
    }
    pthread_mutex_unlock(&rw_table_lock);
    return rc;
}

static int rw_call(void* rwlock, int op) {
    pthread_rwlock_t* rw = NULL;
    int rc = rw_get_or_create(rwlock, &rw);
    if (rc != 0) return rc;
    switch (op) {
        case 0: return pthread_rwlock_rdlock(rw);
        case 1: return pthread_rwlock_wrlock(rw);
        default: return pthread_rwlock_unlock(rw);
    }
}

int abspace_rwlock_rdlock(void* rwlock) { return rw_call(rwlock, 0); }
int abspace_rwlock_wrlock(void* rwlock) { return rw_call(rwlock, 1); }
int abspace_rwlock_unlock(void* rwlock) { return rw_call(rwlock, 2); }

int abspace_condattr_init(void* attr) {
    if (!attr) return EINVAL;
    memset(attr, 0, sizeof(int)); // bionic pthread_condattr_t is one int
    return 0;
}

int abspace_condattr_destroy(void* attr) {
    if (!attr) return EINVAL;
    return 0;
}

void abspace_glGetUniformfv(unsigned int program, int location, float* params) {
    // vitaGL does not expose desktop glGetUniformfv.  The engine uses this
    // only to query scalar uniform state; most callers receive -1 (which
    // returns the immutable zero default).  Preserve memory safety and report
    // the missing reflection path until the uniform-value tracker supersedes it.
    (void) program;
    (void) location;
    if (params) params[0] = 0.0f;
}

const unsigned int* abspace_find_exidx(unsigned int pc, int* count) {
    // libgcc's ARM unwinder calls this to locate the guest's .ARM.exidx table.
    // Returning NULL (as the template did) makes every C++ throw abort during
    // unwinding, even when the guest has a matching catch handler.
    if (!count) return NULL;
    if (so_mod.exidx_base &&
        pc >= (unsigned int) so_mod.text_base &&
        pc < (unsigned int) (so_mod.text_base + so_mod.text_size)) {
        *count = (int) (so_mod.exidx_size / 8);
        return (const unsigned int*) so_mod.exidx_base;
    }
    *count = 0;
    return NULL;
}

static unsigned g_alloc_calls;
static SceKernelLwMutexWork g_dl_lock;
static volatile int g_dl_lock_ready;
#if defined(DEBUG_SOLOADER) || defined(ABSPACE_TOUR)
static volatile int g_dl_owner;
#endif

static void dl_lock_acquire(void) {
    if (!g_dl_lock_ready) {
        sceKernelCreateLwMutex(&g_dl_lock, "guest_heap", 0, 0, NULL);
        g_dl_lock_ready = 1;
    }
    sceKernelLockLwMutex(&g_dl_lock, 1, NULL);
#if defined(DEBUG_SOLOADER) || defined(ABSPACE_TOUR)
    g_dl_owner = sceKernelGetThreadId();
#endif
}

#if defined(DEBUG_SOLOADER) || defined(ABSPACE_TOUR)
// For a hang, see main.c: who has the heap, if not nobody
int guest_heap_owner(void) {
    if (sceKernelTryLockLwMutex(&g_dl_lock, 1) >= 0) { sceKernelUnlockLwMutex(&g_dl_lock, 1); return 0; }
    return g_dl_owner;
}
#endif

static void dl_lock_release(void) {
    sceKernelUnlockLwMutex(&g_dl_lock, 1);
}

// The game makes some 1500 small allocations and frees per frame, nearly all on the
// main thread.  That thread, and the drawing one, keep freed small blocks to themselves and hands them out again
// without a lock; for dlmalloc they simply stay in use.
#define KEEP_MAX   256                  // largest chunk kept, in bytes
#define KEEP_COUNT 48                   // blocks kept per size
typedef struct Kept { struct Kept *next; } Kept;
static struct { Kept *first; unsigned count; } g_kept[2][KEEP_MAX / 8 + 1];
uintptr_t g_main_stack, g_draw_stack;
size_t g_main_stack_size;

void guest_heap_main_thread(void *stack, size_t size) {
    g_main_stack = (uintptr_t) stack;
    g_main_stack_size = size;
}

static inline void *kept_take(size_t size) {
    const int who = guest_thread();
    if (size > KEEP_MAX - 4 || who < 0) return NULL;
    size_t chunk = size < 12 ? 16 : (size + 4 + 7) & ~(size_t) 7;       // as in dlmalloc
    Kept *k = g_kept[who][chunk / 8].first;
    if (k) {
        g_kept[who][chunk / 8].first = k->next;
        g_kept[who][chunk / 8].count--;
    }
    return k;
}

static inline bool kept_put(void *ptr) {
    const int who = guest_thread();
    if (who < 0) return false;
    if ((uintptr_t) ptr - (uintptr_t) g_guest_arena >= GUEST_ARENA_BYTES || ((uintptr_t) ptr & 7)) return false;
    size_t head = ((const size_t *) ptr)[-1], chunk = head & ~(size_t) 7;
    if (!(head & 2) || chunk < 16 || chunk > KEEP_MAX) return false;    // 2: in use
    if (g_kept[who][chunk / 8].count >= KEEP_COUNT || g_kept[who][chunk / 8].first == ptr) return false;
    Kept *k = ptr;
    k->next = g_kept[who][chunk / 8].first;
    g_kept[who][chunk / 8].first = k;
    g_kept[who][chunk / 8].count++;
    return true;
}

static void guest_heap_sample(void) {
    ++g_alloc_calls;
    STAT(alloc, 1);
}

void* abspace_malloc(size_t size) {
    void *kept = kept_take(size);
    if (kept) { STAT(alloc, 1); STAT(kept, 1); return kept; }
    dl_lock_acquire();
    void* p = dlmalloc(size);
    guest_heap_sample();
    if (!p) {
        l_error("guest malloc(%u) FAILED (heap footprint=%u of %u) caller=%p", (unsigned) size,
                (unsigned) dlmalloc_footprint(), (unsigned) GUEST_ARENA_BYTES,
                __builtin_return_address(0));
    }
    else if (size >= 64u * 1024u) l_info("guest malloc(%u) -> %p", (unsigned) size, p);
    dl_lock_release();
    return p;
}

void* abspace_calloc(size_t count, size_t size) {
    dl_lock_acquire();
    void* p = dlcalloc(count, size);
    guest_heap_sample();
    if (!p) {
        l_error("guest calloc(%u, %u) FAILED (heap footprint=%u of %u) caller=%p",
                (unsigned) count, (unsigned) size, (unsigned) dlmalloc_footprint(), (unsigned) GUEST_ARENA_BYTES,
                __builtin_return_address(0));
    }
    else if (count && size >= 64u * 1024u / count)
        l_info("guest calloc(%u, %u) -> %p", (unsigned) count, (unsigned) size, p);
    dl_lock_release();
    return p;
}

void* abspace_realloc(void* ptr, size_t size) {
    // Lua resizes constantly.  A new block, or one that already has the room, needs no lock.
    if (!ptr) return abspace_malloc(size);
    if (size && size <= KEEP_MAX - 4 && guest_thread() >= 0 &&
        (uintptr_t) ptr - (uintptr_t) g_guest_arena < GUEST_ARENA_BYTES && !((uintptr_t) ptr & 7)) {
        const size_t head = ((const size_t *) ptr)[-1], chunk = head & ~(size_t) 7;
        const size_t need = size < 12 ? 16 : (size + 4 + 7) & ~(size_t) 7;
        if ((head & 2) && chunk >= 16 && chunk <= KEEP_MAX) {
            if (need == chunk) { STAT(re_same, 1); return ptr; }
            void *p = kept_take(size);
            if (p) {
                const size_t old = chunk - 4;
                memcpy(p, ptr, old < size ? old : size);
                abspace_free(ptr);
                STAT(re_same, 1);
                return p;
            }
        }
    }
    dl_lock_acquire();
    void* p = dlrealloc(ptr, size);
    guest_heap_sample();
    if (!p && size) {
        l_error("guest realloc(%p, %u) FAILED (heap footprint=%u of %u) caller=%p",
                ptr, (unsigned) size, (unsigned) dlmalloc_footprint(), (unsigned) GUEST_ARENA_BYTES, __builtin_return_address(0));
    }
    else if (size >= 64u * 1024u) l_info("guest realloc(%p, %u) -> %p", ptr, (unsigned) size, p);
    dl_lock_release();
    return p;
}

void abspace_free(void* ptr) {
    if (!ptr) return;
    tree_freed(ptr);
    if (kept_put(ptr)) { STAT(free, 1); return; }
    dl_lock_acquire();
    dlfree(ptr);
    STAT(free, 1);
    dl_lock_release();
}

void* abspace_memalign(size_t alignment, size_t size) {
    dl_lock_acquire();
    void* p = dlmemalign(alignment, size);
    guest_heap_sample();
    if (!p) l_error("guest memalign(%u, %u) FAILED caller=%p", (unsigned)alignment,
                    (unsigned)size, __builtin_return_address(0));
    else if (size >= 64u * 1024u)
        l_info("guest memalign(%u, %u) -> %p", (unsigned)alignment, (unsigned)size, p);
    dl_lock_release();
    return p;
}

char* abspace_strdup(const char* text) {
    if (!text) return NULL;
    size_t n = strlen(text) + 1u;
    dl_lock_acquire();
    char* p = (char*) dlmalloc(n);
    guest_heap_sample();
    if (!p) l_error("guest strdup(%u) FAILED caller=%p", (unsigned)n, __builtin_return_address(0));
    else {
        memcpy(p, text, n);
        if (n >= 64u * 1024u)
            l_info("guest strdup(%u) -> %p", (unsigned)n, p);
    }
    dl_lock_release();
    return p;
}

long abspace_sysconf(int name) {
    // Bionic numeric names differ from newlib, so never forward the value.
    switch (name) {
        case 2:   return 100;   // _SC_CLK_TCK
        case 4:   return 64;    // _SC_OPEN_MAX
        case 39:  // _SC_PAGESIZE
        case 40:  // _SC_PAGE_SIZE
            return 4096;
        case 44:  return 4;     // _SC_PTHREAD_DESTRUCTOR_ITERATIONS
        case 96:  // _SC_NPROCESSORS_CONF
        case 97:  // _SC_NPROCESSORS_ONLN
            return 4;
        case 98: { // _SC_PHYS_PAGES
            return 32768; // conservative 128 MiB view used only for advisory sizing
        }
        case 99: { // _SC_AVPHYS_PAGES
            return 24576; // conservative advisory figure; SceKernelFreeMemorySizeInfo is unavailable in the pinned stubs
        }
        case 100: return 32;    // _SC_ATEXIT_MAX
        case 101: return 16;    // _SC_IOV_MAX
        default:
            errno = EINVAL;
            return -1;
    }
}
