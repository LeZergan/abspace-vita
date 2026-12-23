// Extra languages: the port's own translations, plus accented letters that are
// assembled at run time from the letters in the player's copy of the game.
#pragma once
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Returns a malloc'ed copy of an asset of the original game, or NULL.
typedef void *(*i18n_read)(const char *name, unsigned *size);

// Picks the language (SCE_SYSTEM_PARAM_LANG_*); false if there is nothing to add.
bool i18n_init(int console_language);

// Returns a malloc'ed replacement for asset `name`, or NULL to use the original.
void *i18n_asset(const char *name, unsigned *size, i18n_read read);

#ifdef __cplusplus
}
#endif
