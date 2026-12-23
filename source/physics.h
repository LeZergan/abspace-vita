#ifndef ABSPACE_PHYSICS_H
#define ABSPACE_PHYSICS_H

#include <so_util/so_util.h>
#include <stdbool.h>
#include <stdint.h>

void physics_install(so_module *mod);
void step_install(so_module *mod);
void sprites_install(so_module *mod);
void binding_install(so_module *mod);
void flush_install(so_module *mod);
// step.c: whether the solver is at work on another core, and b2Body::SetTransform() that
// then waits until it is done
bool step_busy(void);
void step_place(uint8_t *body, const float *at, uint32_t angle);

#endif
