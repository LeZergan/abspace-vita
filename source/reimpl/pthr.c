/*
 * Copyright (C) 2021      Andy Nguyen
 * Copyright (C) 2022      Rinnegatamante
 * Copyright (C) 2022      GrapheneCt
 * Copyright (C) 2022-2024 Volodymyr Atamanenko
 *
 * This software may be modified and distributed under the terms
 * of the MIT license. See the LICENSE file for details.
 */

#include "reimpl/pthr.h"

#include <errno.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/threadmgr.h>
#include <stdatomic.h>

#include "utils/utils.h"
#include "utils/logger.h"
#include "utils/stats.h"

#define BIONIC_PTHREAD_COND_INITIALIZER              0
#define BIONIC_PTHREAD_MUTEX_INITIALIZER             0
#define BIONIC_PTHREAD_RECURSIVE_MUTEX_INITIALIZER   0x4000
#define BIONIC_PTHREAD_ERRORCHECK_MUTEX_INITIALIZER  0x8000

enum {
    BIONIC_PTHREAD_MUTEX_NORMAL = 0,
    BIONIC_PTHREAD_MUTEX_RECURSIVE = 1,
    BIONIC_PTHREAD_MUTEX_ERRORCHECK = 2,

    BIONIC_PTHREAD_MUTEX_ERRORCHECK_NP = BIONIC_PTHREAD_MUTEX_ERRORCHECK,
    BIONIC_PTHREAD_MUTEX_RECURSIVE_NP  = BIONIC_PTHREAD_MUTEX_RECURSIVE,

    BIONIC_PTHREAD_MUTEX_DEFAULT = BIONIC_PTHREAD_MUTEX_NORMAL
};

#define PTHR_INLINE static inline __attribute__((always_inline))

// Guest (bionic) mutexes/conds are 4 bytes; we store a pointer to a host object
// in them.  Host objects live in fixed pools and remember which guest address
// owns them, so checking whether a guest word is already initialised is O(1)
// and lock-free.  This runs on every guest lock, i.e. thousands of times/frame.
typedef struct { pthread_mutex_t host; const void *volatile owner; } mutex_slot;
typedef struct { pthread_cond_t host; const void *volatile owner; } cond_slot;

#define PTHR_MAX_MUTEXES 8192
#define PTHR_MAX_CONDS   2048
static mutex_slot mutex_slots[PTHR_MAX_MUTEXES];
static cond_slot cond_slots[PTHR_MAX_CONDS];
static unsigned mutex_hint, cond_hint;

// Statically initialised so that there is no creation race.
static pthread_mutex_t pthr_init_mutex = PTHREAD_MUTEX_INITIALIZER;
static void object_init_lock(void) { pthread_mutex_lock(&pthr_init_mutex); }
static void object_init_unlock(void) { pthread_mutex_unlock(&pthr_init_mutex); }

#define DEFINE_SLOT_HELPERS(kind, count) \
PTHR_INLINE kind##_slot *kind##_slot_of(const void *guest, const void *host) { \
    uintptr_t off = (uintptr_t) host - (uintptr_t) kind##_slots; \
    if (off >= sizeof(kind##_slots) || off % sizeof(kind##_slot)) return NULL; \
    kind##_slot *s = (kind##_slot *) host; \
    return s->owner == guest ? s : NULL; \
} \
static kind##_slot *kind##_slot_alloc(void) { \
    for (unsigned n = 0; n < count; n++) { \
        kind##_slot *s = &kind##_slots[(kind##_hint + n) % count]; \
        if (!s->owner) { kind##_hint = (kind##_hint + n + 1) % count; return s; } \
    } \
    return NULL; \
}
DEFINE_SLOT_HELPERS(mutex, PTHR_MAX_MUTEXES)
DEFINE_SLOT_HELPERS(cond, PTHR_MAX_CONDS)

// null check for `attr` must be performed before this
PTHR_INLINE int _attr_t_static_init(pthread_attr_t_bionic * attr) {
    if (attr->magic != 0x42424242) {
        attr->magic = 0x42424242;
        attr->real_ptr = malloc(sizeof(pthread_attr_t));
        return pthread_attr_init(attr->real_ptr);
    }
    return 0;
}

// (Re)creates the host mutex.  `explicit_init` is pthread_mutex_init(): it must
// always yield a fresh mutex, even if recycled guest memory still holds a
// pointer to its previous host object.
static int mutex_create(pthread_mutex_t_bionic *mutex, const pthread_mutexattr_t *attr, bool explicit_init) {
    object_init_lock();
    mutex_slot *s = mutex_slot_of(mutex, mutex->real_ptr);
    if (s && !explicit_init) {          // another thread won the race
        object_init_unlock();
        return 0;
    }

    int kind = PTHREAD_MUTEX_NORMAL;
    if (attr) pthread_mutexattr_gettype((pthread_mutexattr_t *) attr, &kind);
    else if (!explicit_init) {
        int word = *(int *) mutex;
        if (word == BIONIC_PTHREAD_RECURSIVE_MUTEX_INITIALIZER) kind = PTHREAD_MUTEX_RECURSIVE;
        else if (word == BIONIC_PTHREAD_ERRORCHECK_MUTEX_INITIALIZER) kind = PTHREAD_MUTEX_ERRORCHECK;
    }

    if (s) pthread_mutex_destroy(&s->host);
    else s = mutex_slot_alloc();
    if (!s) {
        object_init_unlock();
        l_fatal("out of host mutexes (%d) for guest=%p", PTHR_MAX_MUTEXES, (void *) mutex);
        return ENOMEM;
    }

    pthread_mutexattr_t mutattr;
    pthread_mutexattr_init(&mutattr);
    pthread_mutexattr_settype(&mutattr, kind);
    int ret = pthread_mutex_init(&s->host, &mutattr);
    pthread_mutexattr_destroy(&mutattr);
    if (ret == 0) {
        s->owner = mutex;
        __sync_synchronize();           // publish only a complete object
        mutex->real_ptr = &s->host;
    } else {
        s->owner = NULL;
        mutex->real_ptr = NULL;
        l_error("mutex initialization for %p failed: %d", (void *) mutex, ret);
    }
    object_init_unlock();
    return ret;
}

static int cond_create(pthread_cond_t_bionic *cond, bool explicit_init) {
    object_init_lock();
    cond_slot *s = cond_slot_of(cond, cond->real_ptr);
    if (s && !explicit_init) {
        object_init_unlock();
        return 0;
    }
    if (s) pthread_cond_destroy(&s->host);
    else s = cond_slot_alloc();
    if (!s) {
        object_init_unlock();
        l_fatal("out of host condvars (%d) for guest=%p", PTHR_MAX_CONDS, (void *) cond);
        return ENOMEM;
    }
    // Bionic and newlib condattr layouts differ; host defaults are sufficient.
    int ret = pthread_cond_init(&s->host, NULL);
    if (ret == 0) {
        s->owner = cond;
        __sync_synchronize();
        cond->real_ptr = &s->host;
    } else {
        s->owner = NULL;
        cond->real_ptr = NULL;
        l_error("cond initialization for %p failed: %d", (void *) cond, ret);
    }
    object_init_unlock();
    return ret;
}

// Lazy initialisation for statically initialised guest objects.
PTHR_INLINE int mutex_ready(pthread_mutex_t_bionic *mutex) {
    return mutex_slot_of(mutex, mutex->real_ptr) ? 0 : mutex_create(mutex, NULL, false);
}
PTHR_INLINE int cond_ready(pthread_cond_t_bionic *cond) {
    return cond_slot_of(cond, cond->real_ptr) ? 0 : cond_create(cond, false);
}

typedef struct { void *(*start)(void *); void *param; } worker_start;

static void *worker_entry(void *arg) {
    worker_start w = *(worker_start *) arg;
    free(arg);
    // Keep loaders and network helpers off core 0, where frames are produced.
    sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), SCE_KERNEL_CPU_MASK_USER_1 | SCE_KERNEL_CPU_MASK_USER_2);
    return w.start(w.param);
}

int pthread_create_soloader(pthread_t *thread, const pthread_attr_t_bionic *attr, void *(*start)(void *), void *param) {
    int ret;
    static unsigned create_calls;
    l_info("pthread_create #%u start=%p attr=%p", ++create_calls, (void*)start, (void*)attr);

    worker_start *w = malloc(sizeof(*w));
    if (!w) return EAGAIN;
    w->start = start;
    w->param = param;

    if (!attr) {
        pthread_attr_t a;
        pthread_attr_init(&a);
        pthread_attr_setstacksize(&a, 512 * 1024);
        ret = pthread_create(thread, &a, worker_entry, w);
        pthread_attr_destroy(&a);
    } else{
        _attr_t_static_init((pthread_attr_t_bionic *) attr);
        pthread_attr_setstacksize(attr->real_ptr, 512 * 1024);
        ret = pthread_create(thread, attr->real_ptr, worker_entry, w);
    }

    if (ret != 0) free(w);
    return ret;
}

int pthread_mutexattr_init_soloader(pthread_mutexattr_t *attr)
{
    return pthread_mutexattr_init(attr);
}

int pthread_mutexattr_settype_soloader(pthread_mutexattr_t *attr, int type)
{
    return pthread_mutexattr_settype(attr, type);
}

int pthread_mutexattr_destroy_soloader(pthread_mutexattr_t *attr)
{
    return pthread_mutexattr_destroy(attr);
}

int pthread_kill_soloader(pthread_t thread, int sig)
{
    return pthread_kill(thread, sig);
}

int pthread_mutex_init_soloader(pthread_mutex_t_bionic *uid, const pthread_mutexattr_t *attr)
{
    if (!uid) return EINVAL;
    return mutex_create(uid, attr, true);
}

int pthread_mutex_destroy_soloader(pthread_mutex_t_bionic *mutex)
{
    if (!mutex) return 0;
    object_init_lock();
    int ret = 0;
    mutex_slot *s = mutex_slot_of(mutex, mutex->real_ptr);
    if (s) {                            // else: static object that was never used
        ret = pthread_mutex_destroy(&s->host);
        if (ret == 0) {
            mutex->real_ptr = NULL;
            s->owner = NULL;
        }
    }
    object_init_unlock();
    return ret;
}

int pthread_mutex_lock_soloader(pthread_mutex_t_bionic *mutex)
{
    if (!mutex) return EINVAL;
    if (mutex_ready(mutex) != 0) return ENOMEM;
    STAT(lock, 1);
    int ret = pthread_mutex_lock(mutex->real_ptr);
    if (ret != 0) {
        l_error("pthread_mutex_lock guest=%p host=%p returned %d", (void*)mutex,
                (void*)mutex->real_ptr, ret);
    }
    return ret;
}

int pthread_mutex_trylock_soloader(pthread_mutex_t_bionic *mutex)
{
    if (!mutex) return EINVAL;
    if (mutex_ready(mutex) != 0) return ENOMEM;
    return pthread_mutex_trylock(mutex->real_ptr);
}

int pthread_mutex_unlock_soloader(pthread_mutex_t_bionic *mutex)
{
    if (!mutex) return EINVAL;
    if (!mutex_slot_of(mutex, mutex->real_ptr)) {
        l_error("pthread_mutex_unlock guest=%p was never locked", (void*)mutex);
        return EINVAL;
    }
    int ret = pthread_mutex_unlock(mutex->real_ptr);
    if (ret != 0) {
        l_error("pthread_mutex_unlock guest=%p host=%p returned %d", (void*)mutex,
                (void*)mutex->real_ptr, ret);
    }
    return ret;
}

int pthread_join_soloader(pthread_t thread, void **value_ptr)
{
    // Offline, the game's network requests fail so quickly that a worker can end
    // up releasing (and thus joining) itself.  std::thread turns EDEADLK into an
    // uncaught exception; let the thread clean up after itself instead.
    if (pthread_equal(thread, pthread_self())) {
        l_warn("thread joins itself; detaching it");
        if (value_ptr) *value_ptr = NULL;
        pthread_detach(thread);
        return 0;
    }
    return pthread_join(thread, value_ptr);
}

int pthread_condattr_init_soloader(pthread_condattr_t *attr)
{
    if (!attr) return EINVAL;
    return pthread_condattr_init(attr);
}

int pthread_condattr_destroy_soloader(pthread_condattr_t *attr)
{
    if (!attr) return EINVAL;
    return pthread_condattr_destroy(attr);
}

int pthread_cond_init_soloader(pthread_cond_t_bionic *cond,
                               const pthread_condattr_t *attr)
{
    if (!cond) return EINVAL;

    (void) attr;
    return cond_create(cond, true);
}

int pthread_cond_destroy_soloader(pthread_cond_t_bionic *cond)
{
    if (!cond) return 0;
    object_init_lock();
    int ret = 0;
    cond_slot *s = cond_slot_of(cond, cond->real_ptr);
    if (s) {                            // else: static object that was never used
        ret = pthread_cond_destroy(&s->host);
        if (ret == 0) {
            cond->real_ptr = NULL;
            s->owner = NULL;
        }
    }
    object_init_unlock();
    return ret;
}

int pthread_cond_signal_soloader(pthread_cond_t_bionic *cond)
{
    if (!cond) return EINVAL;

    if (cond_ready(cond) != 0) return ENOMEM;

    STAT(cond, 1);
    return pthread_cond_signal(cond->real_ptr);
}

int pthread_cond_timedwait_soloader(pthread_cond_t_bionic *cond, pthread_mutex_t_bionic *mutex, struct timespec *abstime)
{
    if (!cond || !mutex) return EINVAL;

    if (cond_ready(cond) != 0) return ENOMEM;
    if (mutex_ready(mutex) != 0) return ENOMEM;

    return pthread_cond_timedwait(cond->real_ptr, mutex->real_ptr, abstime);
}

int pthread_cond_timedwait_monotonic_soloader(pthread_cond_t_bionic *cond,
                                               pthread_mutex_t_bionic *mutex,
                                               const struct timespec *abstime) {
    if (!cond || !mutex) return EINVAL;
    if (cond_ready(cond) != 0) return ENOMEM;
    if (mutex_ready(mutex) != 0) return ENOMEM;
    if (!abstime) return pthread_cond_wait(cond->real_ptr, mutex->real_ptr);
    // pthread-embedded's timedwait uses the platform realtime clock. Convert
    // the guest's CLOCK_MONOTONIC absolute deadline if the clocks differ.
    struct timespec mono, real;
    if (clock_gettime(CLOCK_MONOTONIC, &mono) != 0 ||
        clock_gettime(CLOCK_REALTIME, &real) != 0) {
        return pthread_cond_timedwait(cond->real_ptr, mutex->real_ptr, abstime);
    }
    struct timespec converted = *abstime;
    converted.tv_sec += real.tv_sec - mono.tv_sec;
    converted.tv_nsec += real.tv_nsec - mono.tv_nsec;
    if (converted.tv_nsec >= 1000000000L) {
        converted.tv_sec++;
        converted.tv_nsec -= 1000000000L;
    } else if (converted.tv_nsec < 0) {
        converted.tv_sec--;
        converted.tv_nsec += 1000000000L;
    }
    return pthread_cond_timedwait(cond->real_ptr, mutex->real_ptr, &converted);
}


int pthread_cond_wait_soloader(pthread_cond_t_bionic *cond, pthread_mutex_t_bionic *mutex)
{
    if (!cond || !mutex) return EINVAL;

    if (cond_ready(cond) != 0) return ENOMEM;
    if (mutex_ready(mutex) != 0) return ENOMEM;

    // The library loses a wake-up now and then. Waking for nothing is allowed, and the game looks at what it waits
    // for again each time, so a lost one costs a moment instead of stopping the game for good.
    struct timespec t;
    if (clock_gettime(CLOCK_REALTIME, &t) != 0) return pthread_cond_wait(cond->real_ptr, mutex->real_ptr);
    t.tv_nsec += 100 * 1000 * 1000;
    if (t.tv_nsec >= 1000000000L) { t.tv_sec++; t.tv_nsec -= 1000000000L; }
    const int r = pthread_cond_timedwait(cond->real_ptr, mutex->real_ptr, &t);
    return r == ETIMEDOUT ? 0 : r;
}

int pthread_cond_broadcast_soloader(pthread_cond_t_bionic *cond)
{
    if (!cond) return EINVAL;

    if (cond_ready(cond) != 0) return ENOMEM;

    return pthread_cond_broadcast(cond->real_ptr);
}

int pthread_attr_init_soloader(pthread_attr_t_bionic *attr)
{
    if (!attr) return EINVAL;

    return _attr_t_static_init(attr);
}

int pthread_attr_destroy_soloader(pthread_attr_t_bionic *attr)
{
    if (!attr) return 0;
    if (attr->magic != 0x42424242) return 0;

    int ret = pthread_attr_destroy(attr->real_ptr);
    free(attr->real_ptr);
    attr->magic = 0x0;

    return ret;
}

int pthread_attr_setdetachstate_soloader(pthread_attr_t_bionic *attr, int state)
{
    if (!attr) return -1;
    _attr_t_static_init(attr);
    state = !state; // pthread-embedded has JOINABLE/DETACHED swapped compared to BIONIC...
    return pthread_attr_setdetachstate(attr->real_ptr, state);
}

int pthread_attr_setstacksize_soloader(pthread_attr_t_bionic *attr, size_t stacksize) {
    if (!attr) return -1;
    _attr_t_static_init(attr);
    return pthread_attr_setstacksize(attr->real_ptr, stacksize);
}

int pthread_setschedparam_soloader(pthread_t thread, int policy,
                                   const struct sched_param *param)
{
   return pthread_setschedparam(thread, policy, param);
}

int pthread_getschedparam_soloader(pthread_t thread, int *policy,
                                   struct sched_param *param)
{
    return pthread_getschedparam(thread, policy, param);
}

int pthread_detach_soloader(pthread_t thread)
{
    return pthread_detach(thread);
}

int pthread_equal_soloader(const pthread_t t1, const pthread_t t2)
{
    if (t1 == t2)
        return 1;
    if (!t1 || !t2)
        return 0;
    return pthread_equal(t1, t2);
}

pthread_t pthread_self_soloader()
{
    STAT(self, 1);
    return pthread_self();
}

int pthread_once_soloader(volatile int *once_control, void (*init_routine)(void)) {
    if (!once_control || !init_routine)
        return -1;
    // 0 = never run, 1 = running, 2 = done.  Late callers must wait until the
    // initialiser has finished, not merely started.
    if (__atomic_load_n(once_control, __ATOMIC_ACQUIRE) == 2) return 0;
    if (__sync_bool_compare_and_swap(once_control, 0, 1)) {
        (*init_routine)();
        __atomic_store_n(once_control, 2, __ATOMIC_RELEASE);
    } else {
        while (__atomic_load_n(once_control, __ATOMIC_ACQUIRE) != 2)
            sceKernelDelayThread(100);
    }
    return 0;
}

#ifndef MAX_TASK_COMM_LEN
#define MAX_TASK_COMM_LEN 16
#endif

int pthread_setname_np_soloader(pthread_t thread, const char* thread_name) {
    if (thread == 0 || thread_name == NULL) {
        return EINVAL;
    }
    size_t thread_name_len = strlen(thread_name);
    if (thread_name_len >= MAX_TASK_COMM_LEN) {
        return ERANGE;
    }

    sceClibPrintf("PTHREAD: pthread_setname_np with name %s for thread:0x%x\n", thread_name, pthread_self());

    return 0;
}

int sem_destroy_soloader(int * uid) {
    if (sceKernelDeleteSema(*uid) < 0)
        return -1;
    return 0;
}

int sem_getvalue_soloader (int * uid, int * sval) {
    SceKernelSemaInfo info;
    info.size = sizeof(SceKernelSemaInfo);

    if (sceKernelGetSemaInfo(*uid, &info) < 0) return -1;
    if (!sval) sval = malloc(sizeof(int32_t));
    *sval = info.currentCount;
    return 0;
}

int sem_init_soloader (int * uid, int pshared, unsigned int value) {
    *uid = sceKernelCreateSema("sema", 0, (int) value, 0x7fffffff, NULL);
    if (*uid < 0)
        return -1;
    return 0;
}

int sem_post_soloader (int * uid) {
    STAT(sem, 1);
    if (sceKernelSignalSema(*uid, 1) < 0)
        return -1;
    return 0;
}

int sem_timedwait_soloader (int * uid, const struct timespec * abstime) {
    if (sceKernelPollSema(*uid, 1) >= 0)
        return 0;
    if (!abstime) { errno = EINVAL; return -1; }
    long long now = (long long) current_timestamp_ms() * 1000; // us
    long long remaining = (long long) abstime->tv_sec * 1000000 + abstime->tv_nsec / 1000 - now;
    if (remaining > 0) {
        SceUInt timeout = remaining > 0x7fffffff ? 0x7fffffff : (SceUInt) remaining;
        if (sceKernelWaitSema(*uid, 1, &timeout) >= 0)
            return 0;
    }
    errno = ETIMEDOUT;
    return -1;
}

int sem_trywait_soloader (int * uid) {
    if (sceKernelPollSema(*uid, 1) < 0) {
        errno = EAGAIN;
        return -1;
    }
    return 0;
}

int sem_wait_soloader (int * uid) {
    if (sceKernelWaitSema(*uid, 1, NULL) < 0)
        return -1;
    return 0;
}
