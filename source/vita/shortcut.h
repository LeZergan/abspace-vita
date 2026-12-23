#ifndef ABSPACE_SHORTCUT_H
#define ABSPACE_SHORTCUT_H

/// The pictures on the LiveArea page (extras/livearea/template.xml) start the game with a
/// word; vita.lua takes the player there.  1 continue, 2 boss, 3 surprise, 4 map, 5 ice.

/// Looks for a new tap.  Call at the start and after coming back to the game.
void shortcut_poll(void);

/// The last tap, once; 0 for none.
int shortcut_take(void);

#endif
