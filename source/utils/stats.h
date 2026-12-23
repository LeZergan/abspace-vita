#ifndef SOLOADER_STATS_H
#define SOLOADER_STATS_H

// Test builds only: counts what the game asks of the system, logged every five
// seconds as per-frame averages.  Compiles to nothing otherwise.
#ifdef ABSPACE_TOUCH_SCRIPT
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#ifdef __cplusplus
extern "C" {
#endif
#define STATS(X) X(lock) X(lock_recursive) X(cond) X(alloc) X(free) X(clock) X(self) X(asset_read) X(asset_bytes) \
    X(asset_open) X(asset_main) X(file) X(file_main) X(file_us_main) X(sync_main) X(draw) X(vertices) X(program) X(uniform) X(buffer) X(buffer_bytes) \
    X(texture) X(texture_bytes) X(target) X(update_us) X(lua_us) X(lua_calls) X(overlay_us) X(mix_us) X(mix_read) X(readpix) X(sem) X(memcpy_) X(cmp_bytes) X(cmp_same) X(kept) X(tree) X(tree_known) X(tree_same) X(tree_placed) X(tree_ended) X(tree_bump) X(tree_none) X(tree_short) X(tree_full) X(trig) X(trig_new) X(atan) X(atan_new) X(re_same) X(part_us) X(part_calls) X(part_made) X(step_split) X(step_whole) X(step_join)
#define X(n) extern volatile unsigned stat_##n;
STATS(X)
#undef X
extern int stat_main_thread;
#define STAT(n, v) __atomic_fetch_add(&stat_##n, (unsigned) (v), __ATOMIC_RELAXED)
#define STAT_ON_MAIN() (sceKernelGetThreadId() == stat_main_thread)
#define STAT_NOW() ((unsigned) sceKernelGetProcessTimeLow())
void stats_frame(void);
void stats_caller(void *lr);
#ifdef __cplusplus
}
#endif
#else
#define STAT(n, v) ((void) 0)
#define STAT_ON_MAIN() 0
#define STAT_NOW() 0u
#define stats_frame() ((void) 0)
#endif
#endif
