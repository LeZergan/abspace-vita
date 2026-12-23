#ifndef SOLOADER_LOOKUP_H
#define SOLOADER_LOOKUP_H

#include "utils/stats.h"
#include <stdbool.h>
#include <so_util/so_util.h>

// Replaces the game's searches by name; before so_flush_caches().
void lookup_install(so_module *mod);

// The node of a std::map<std::string, ...> with exactly this name, or NULL.
void *tree_get(void *root, const uint8_t *key);
void *tree_get_text(void *root, const char *text, uint32_t len);
// The same for the drawing thread and a name that stays in its place (`name` is the engine's
// std::string itself) and is only ever replaced, not written over.
void *tree_get_placed(void *root, const uint8_t *const *name);

// Nodes that remembered results refer to.  free() must report every block: one that is in
// its group is taken out, and the group's count goes up, which ends whatever was
// remembered about nodes of that group.  The counts only grow.
typedef struct { uint32_t count; void *at[7]; } TreeGroup;
#define TREE_GROUPS 512
extern TreeGroup tree_groups[TREE_GROUPS];
static inline TreeGroup *tree_group(const void *p) {
    return &tree_groups[((uint32_t) (uintptr_t) p * 0x9e3779b1u) >> 23];
}
// What tree_get_placed() relies on; when one of those goes, all with the same count ends.
extern uint32_t tree_placed_count[64];              // these only grow
static inline uint32_t *tree_placed_counter(const void *p) { return &tree_placed_count[((uint32_t) (uintptr_t) p * 0x9e3779b1u) >> 26]; }
enum { TREE_PLACED = 4096 };                        // at most half full
extern void *tree_placed[TREE_PLACED];              // from its place on up to the next NULL; 1: was one
static inline uint32_t tree_place(const void *p) { return ((uint32_t) (uintptr_t) p * 0x9e3779b1u) >> 20; }
static inline void tree_freed(void *p) {
    TreeGroup *const g = tree_group(p);
    for (int i = 0; i < 7; i++) if (g->at[i] == p) {
        g->at[i] = NULL;
        __atomic_fetch_add(&g->count, 1, __ATOMIC_ACQ_REL);
        STAT(tree_bump, 1);
    }
    const void *q;
    for (uint32_t i = tree_place(p); (q = __atomic_load_n(&tree_placed[i], __ATOMIC_ACQUIRE)); i = (i + 1) % TREE_PLACED) if (q == p) {
        __atomic_fetch_add(tree_placed_counter(p), 1, __ATOMIC_ACQ_REL);
        void *was = p;                              // unless the drawing thread is starting again
        __atomic_compare_exchange_n(&tree_placed[i], &was, (void *) 1, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
        STAT(tree_ended, 1);
        break;
    }
}

#endif
