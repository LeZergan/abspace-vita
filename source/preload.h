#ifndef PRELOAD_H
#define PRELOAD_H
#include <stdbool.h>
#include <so_util/so_util.h>

#ifdef __cplusplus
extern "C" {
#endif

/// Replaces the game's MP3 reader with one that can hand out sound decoded ahead of time.
void preload_install(so_module *mod);
/// Starts preparing what the game loads first, on cores 1 and 2.  Main thread, once the
/// game's library is ready.
void preload_start(void);
/// The whole asset if it was prepared (malloc'ed, now the caller's, with room for the
/// terminating zeros), else NULL.  Waits if it is just being prepared.
void *preload_take(const char *name, unsigned *size);
/// The game will soon load this group of sheets, such as "PIGBANG_THEME".
void preload_group(const char *group);
/// Forgets the groups announced before.
void preload_groups_end(void);
/// They are otherwise forgotten when nothing is asked for in four seconds.
void preload_groups_keep(void);
/// Tells which asset is being opened, so that an MP3's sound can be found.
void preload_opened(const char *name);

// asset_manager.cpp: the asset as the game would get it
void *asset_make(const char *name, unsigned *size);

#ifdef __cplusplus
}
#endif
#endif
