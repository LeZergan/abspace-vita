#ifndef ABSPACE_OVERLAY_H
#define ABSPACE_OVERLAY_H

// Link between the port's own Lua script (vita.lua, runs inside the game's Lua)
// and the button layer / icon overlay.  The script reports where the game's
// buttons are; the C side draws Vita icons there and turns presses into taps.

#include <stdbool.h>
#include <so_util/so_util.h>

/// Whether the game has shown a menu yet, that is, whether it has started.
bool overlay_seen_menu(void);

// Matches the names in vita.lua.
typedef enum VitaIcon {
    ICON_CROSS, ICON_CIRCLE, ICON_SQUARE, ICON_TRIANGLE, ICON_L, ICON_R, ICON_START, ICON_SELECT,
    ICON_ZOOM_OUT, ICON_ZOOM_IN, ICON_UP, ICON_DOWN, ICON_LEFT, ICON_RIGHT, ICON_CREDIT, ICON_COUNT, ICON_NONE = -1
} VitaIcon;

typedef enum UiMode { UI_NONE, UI_MENU, UI_PLAY } UiMode;

typedef enum BirdState { BIRD_NONE, BIRD_VISIBLE, BIRD_OFF_SCREEN } BirdState;

typedef struct UiTarget {
    float x, y, hw, hh;         // tap point and half size, in screen pixels
    float ix, iy, size;         // icon centre and height
    int icon;                   // VitaIcon or ICON_NONE (only reachable by D-pad)
} UiTarget;

#define UI_MAX_TARGETS 96

typedef struct UiState {
    UiMode mode;
    int pages;                  // 1: L / R turn pages, 2: the D-pad too
    BirdState bird;             // waiting on the slingshot, at bird_x, bird_y if visible
    float bird_x, bird_y;
    float credit_x, credit_y;   // centre of the port's credit on the main menu; 0 = not shown
    int count;
    UiTarget targets[UI_MAX_TARGETS];
} UiState;

const UiState *ui_state(void);

/// Asks the game to move its camera back to the slingshot.
void ui_show_bird(void);

const UiTarget *ui_target_for(int icon);

/// Points the game's (unused) Lua function "gcinfo" at the bridge.
void lua_bridge_install(so_module *mod);

/// The port's script; served in place of the RovioShelf advertising script.
const void *vita_lua_data(const char *asset, unsigned *size);

typedef struct OverlayQuad { float x, y, size, alpha; int icon; } OverlayQuad;

/// Fills in the icons to show this frame (implemented by the button layer).
int controls_icons(OverlayQuad *out, int max);

/// Loads / draws the atlas.  GL state is saved by the caller.
void overlay_icons_init(void);
void overlay_icons_draw(void);

/// Only the port's credit, larger, in the middle of the screen.
void overlay_credit_screen(float alpha);

#endif
