#ifndef ABSPACE_COMPAT_EXTRA_H
#define ABSPACE_COMPAT_EXTRA_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

unsigned long abspace_getauxval(unsigned long type);
int abspace_sigprocmask(int how, const void *set, void *oldset);
int abspace_sigaction(int signum, const void *act, void *oldact);
void *abspace_getpwuid(unsigned int uid);
int abspace_statfs(const char *path, void *buf);
ssize_t abspace_writev(int fd, const void *iov, int iovcnt);
int abspace_fnmatch(const char *pattern, const char *string, int flags);

int abspace_rwlock_init(void *rwlock);
int abspace_rwlock_destroy(void *rwlock);
int abspace_rwlock_rdlock(void *rwlock);
int abspace_rwlock_wrlock(void *rwlock);
int abspace_rwlock_unlock(void *rwlock);

int abspace_condattr_init(void *attr);
int abspace_condattr_destroy(void *attr);
void abspace_glGetUniformfv(unsigned int program, int location, float *params);
const unsigned int *abspace_find_exidx(unsigned int pc, int *count);
void *abspace_malloc(size_t size);
void *abspace_calloc(size_t count, size_t size);
void *abspace_realloc(void *ptr, size_t size);
void abspace_free(void *ptr);
long abspace_sysconf(int name);
void *abspace_memalign(size_t alignment, size_t size);
char *abspace_strdup(const char *text);
void guest_heap_main_thread(void *stack, size_t size);      // before the game starts

// Whether this is the game's thread, judged by where the stack is: no system call.
extern uintptr_t g_main_stack;
extern size_t g_main_stack_size;
static inline int guest_on_main_thread(void) {
    return (uintptr_t) __builtin_frame_address(0) - g_main_stack < g_main_stack_size;
}
// Two threads run much of the engine each frame and remember things, each for itself:
// 0 the main one, 1 the drawing one (draw.c); -1: another.
enum { DRAW_STACK = 512 * 1024 };
extern uintptr_t g_draw_stack;
static inline int guest_thread(void) {
    const uintptr_t at = (uintptr_t) __builtin_frame_address(0);
    return at - g_main_stack < g_main_stack_size ? 0 : at - g_draw_stack < DRAW_STACK ? 1 : -1;
}

#ifdef __cplusplus
}
#endif

#endif
