#pragma once
#include <stdbool.h>
#include <stdint.h>
// The game's GL calls on a thread of their own, see glqueue.c.
void *glqueue_function(const char *name);   // what the game gets for this GL function, or NULL
void glqueue_sync(void);                    // everything asked for so far is done
void glqueue_swap(void);                    // ends the frame

// For flush.c: a batch of triangles with the state of the last draw.
uint32_t glqueue_mark(void);                // changes with every call that is asked for
bool glqueue_layout(void);                  // the last draw was such a batch
bool glqueue_batch(uint32_t texture, const void *place, const void *uv, uint32_t count);     // texture 0: the same
bool glqueue_was_batch(uint32_t from, uint32_t texture, const void *place, const void *uv, uint32_t count);
