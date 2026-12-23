#pragma once
#include <so_util/so_util.h>
#include <stdbool.h>
#include <stdint.h>
// The engine's drawing on a thread of its own, see draw.c.
void draw_install(so_module *mod);
extern bool draw_open;                      // the scripts are drawing: calls below take what they are given
extern uint32_t draw_asked, draw_done;      // main thread: they differ while there is work
extern uint32_t draw_harmless;              // a function of ours that waits by itself where it has to
extern uint8_t *draw_capture;               // see drawing the gravity fields
void draw_sync(void);                       // all of it is done; the main thread may use the engine again
void draw_end(void);
void draw_before_call(uint32_t function);   // a script calls into the engine
uint32_t *draw_note(void (*run)(const uint32_t *a), uint32_t words);    // room for a command's arguments
void draw_noted(bool much);
bool draw_on_thread(void);
// sprites.c, for the background's layers
extern bool sprites_native;
void placed_draw(uint8_t *res, const uint8_t **name, float x, float y, int v, int h);
bool drawn_pieces(uint8_t *scene, uint8_t *layer, uint8_t *st, const float *s);
int placed_pivot_x(uint8_t *res, const uint8_t **name);
int placed_pivot_y(uint8_t *res, const uint8_t **name);

bool draw_swap(void (*swap)(void));         // the frame ends behind the drawing; false: do it now
extern unsigned draw_slack;                 // us each frame waits for the display, about
#ifdef ABSPACE_CHECKS
extern bool draw_watching;                  // see draw.c
#else
enum { draw_watching = 0 };
#endif

static inline bool draw_busy(void) { return draw_asked != __atomic_load_n(&draw_done, __ATOMIC_ACQUIRE) || draw_watching; }
