#ifndef SOLOADER_PARTICLES_H
#define SOLOADER_PARTICLES_H

#include <so_util/so_util.h>

// Makes creating particles cheaper; before so_flush_caches().
void particles_install(so_module *mod);

#endif
