/*
 * Copyright (C) 2025 Volodymyr Atamanenko
 *
 * This software may be modified and distributed under the terms
 * of the MIT license. See the LICENSE file for details.
 */

#include <string.h>
#include <stdbool.h>
#include "reimpl/controls.h"
#include "vita/overlay.h"

#include <math.h>
#include <psp2/apputil.h>
#include <psp2/ctrl.h>
#include <psp2/system_param.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/touch.h>
#include <psp2/kernel/clib.h>



void coord_normalize(float * x, float * y, float deadzone) {
    float magnitude = sqrtf((*x * *x) + (*y * *y));
    if (magnitude < deadzone) {
        *x = 0;
        *y = 0;
        return;
    }

    // normalize
    *x = *x / magnitude;
    *y = *y / magnitude;

    float multiplier = ((magnitude - deadzone) / (1 - deadzone));
    *x = *x * multiplier;
    *y = *y * multiplier;
}

static void read_confirm_button(void);

void controls_init() {
    // Enable analog sticks and touchscreen
    sceCtrlSetSamplingModeExt(SCE_CTRL_MODE_ANALOG_WIDE);
    sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, 1);
    read_confirm_button();
}

void poll_touch();
void poll_pad();

void controls_poll() {
    poll_pad();
    poll_touch();
}

#ifdef ABSPACE_TOUCH_SCRIPT
// Test builds only: replaces the panel (and buttons) with DATA_PATH "touch.txt".
// Lines: "<ms> <0 down|1 up|2 move|3 press button|4 release|6 left stick|7 right stick|8 resume> <x or button mask> <y> <finger>".
// Every touch gets a fresh, increasing id, exactly like the real panel.
#include <stdio.h>
#include <psp2/kernel/threadmgr.h>
#include "utils/logger.h"
static uint32_t script_buttons;
static uint8_t script_stick[4] = { 128, 128, 128, 128 };
int script_resume;
// event 9: seconds per level, levels per world, first world
#ifdef ABSPACE_TOUR
float script_tour[3] = { ABSPACE_TOUR };
#else
float script_tour[3];
#endif
static SceTouchReport cur[2];
static bool down[2];
static uint8_t next_id = 37;
void script_touch(int event, float x, float y) {
    if (event == 0) { cur[0].id = next_id++ & 127; down[0] = true; }
    if (event == 1) { down[0] = false; return; }
    cur[0].x = (int16_t) (x * 2);
    cur[0].y = (int16_t) (y * 2);
}
static int script_peek(SceTouchData *out) {
    static FILE *f;
    static bool tried, pending;
    static unsigned at;
    static int event, finger;
    static float x, y;
    static SceUInt64 start;
    if (!tried) {
        tried = true;
        start = sceKernelGetSystemTimeWide();
        f = fopen(DATA_PATH "touch.txt", "r");
    }
    unsigned now = (unsigned) ((sceKernelGetSystemTimeWide() - start) / 1000);
    if (f && !pending && fscanf(f, "%u %d %f %f %d", &at, &event, &x, &y, &finger) != 5) { fclose(f); f = NULL; }
    if (f) {
        pending = now < at;
        if (!pending) {
            if (event != 2) l_info("touch script: t=%u event=%d (%.0f, %.0f) finger %d", now, event, x, y, finger);
            extern int gl_trace_request;
            if (event == 5) gl_trace_request = 1;
            else if (event == 6) { script_stick[0] = (uint8_t) x; script_stick[1] = (uint8_t) y; }
            else if (event == 7) { script_stick[2] = (uint8_t) x; script_stick[3] = (uint8_t) y; }
            else if (event == 8) script_resume = 1;
            else if (event == 10) { extern void shortcut_set(int n); shortcut_set((int) x); }
            else if (event == 9) { script_tour[1] = y; script_tour[2] = (float) finger; script_tour[0] = x; }
            else if (event == 3) script_buttons |= (uint32_t) x;
            else if (event == 4) script_buttons &= ~(uint32_t) x;
            else {
                if (event == 0) { cur[finger & 1].id = next_id++ & 127; down[finger & 1] = true; }
                if (event == 1) down[finger & 1] = false;
                cur[finger & 1].x = (int16_t) (x * 2);
                cur[finger & 1].y = (int16_t) (y * 2);
            }
        }
    }
    memset(out, 0, sizeof(*out));
    for (int i = 0; i < 2; i++) if (down[i]) out->report[out->reportNum++] = cur[i];
    return 0;
}
#define sceTouchPeek(port, data, n) script_peek(data)
#endif

// ---- Button controls --------------------------------------------------------
// The game is touch-only, so buttons drive an on-screen pointer and synthetic
// fingers.  They join the real touch reports below and share the finger mapper.
// vita.lua reports the buttons on screen (overlay.h), which gives every icon a
// matching button and lets the D-pad jump from one to the next.
//   left stick, D-pad   menus: next button, or page at the edge
//   right stick         menus: move the pointer freely
//   left stick          in a level: move the pointer, aim
//   D-pad               in a level: power-ups, and fine aiming
//                       while Cross is held
//   Cross               press what the pointer is on; in a level grab the bird on
//                       the slingshot, steer to aim, release to fire
//   other buttons       press the button that shows their icon
//   R / L               turn pages; in a level zoom in / out (also right stick)
//   Circle, Start       without an icon: back / pause (Android's Back key)
enum { ID_POINTER = 200, ID_PINCH_A, ID_PINCH_B, ID_TAP };     // real ids stay below 128

static struct {
    float x, y;
    bool visible, pressed;
    bool on_bird;                   // this press grabbed the bird by itself
    float idle;                     // seconds without pointer input
    int zoom;                       // +1 in, -1 out, 0 none
    float spread;                   // current pinch half-distance, 0 = fingers up
} ptr = { .x = 480.f, .y = 272.f };

// A tap or swipe made on the player's behalf.
static struct { float x, y, dx; float left; } tap;

static struct {
    bool pad;                       // buttons were used last (not the touch screen)
    float alpha;                    // of the icons
    float hint;                     // seconds left for the zoom hint in a level
    UiMode mode;
    float repeat;                   // until a held D-pad direction moves on
    bool swapped;                   // Circle confirms (system setting, e.g. Japan)
} pad_ui = { .pad = true };

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

static const UiTarget *pointer_on_button(void) {
    const UiState *u = ui_state();
    if (!ptr.visible) return NULL;
    for (int i = 0; i < u->count; i++) {
        const UiTarget *t = &u->targets[i];
        if (fabsf(ptr.x - t->x) <= t->hw && fabsf(ptr.y - t->y) <= t->hh) return t;
    }
    return NULL;
}

bool controls_pointer(float *x, float *y, bool *pressed) {
    *x = ptr.x;
    *y = ptr.y;
    *pressed = ptr.pressed;
    // In menus the chosen button shows the Cross icon instead.
    return ptr.visible && !(ui_state()->mode == UI_MENU && pointer_on_button());
}

bool controls_icons_visible(void) { return pad_ui.alpha > 0.f && ui_state()->mode != UI_NONE; }

int controls_icons(OverlayQuad *out, int max) {
    const UiState *u = ui_state();
    int n = 0;
    if (!controls_icons_visible()) return 0;
    #define ICON(ID, X, Y, S, A) do { if (n < max) out[n++] = (OverlayQuad) { X, Y, S, (A) * pad_ui.alpha, ID }; } while (0)
    for (int i = 0; i < u->count; i++) {
        const UiTarget *t = &u->targets[i];
        int icon = t->icon;
        if (icon == ICON_NONE) continue;
        // Cross follows the pointer while that is on screen.
        if (icon == ICON_CROSS && ptr.visible) continue;
        if (pad_ui.swapped && icon <= ICON_CIRCLE) icon = icon == ICON_CROSS ? ICON_CIRCLE : ICON_CROSS;
        ICON(icon, t->ix, t->iy, t->size, u->mode == UI_PLAY ? 0.8f : 1.f);
    }
    int confirm = pad_ui.swapped ? ICON_CIRCLE : ICON_CROSS;
    const UiTarget *on = u->mode == UI_MENU ? pointer_on_button() : NULL;
    if (on) {
        float dx = (on->hw < 70.f ? on->hw : 70.f) * 0.68f, dy = (on->hh < 70.f ? on->hh : 70.f) * 0.62f;
        if (on->icon != ICON_NONE && on->icon != ICON_CROSS) { dx = -dx; dy = -dy; }     // its own is opposite
        float size = clampf(on->hw * 1.05f, 44.f, 52.f) * (ptr.pressed ? 0.88f : 1.f);
        ICON(confirm, clampf(on->x + dx, 28.f, 932.f), clampf(on->y + dy, 28.f, 516.f), size, 1.f);
    }
    if (u->mode == UI_MENU && u->pages) {
        ICON(ICON_L, 34.f, 272.f, 58.f, 0.95f);
        ICON(ICON_R, 926.f, 272.f, 58.f, 0.95f);
    } else if (u->mode == UI_PLAY) {
        if (u->bird == BIRD_VISIBLE && !ptr.pressed && !pointer_on_button()) ICON(confirm, u->bird_x + 34.f, u->bird_y + 26.f, 42.f, 0.9f);
        float a = clampf(pad_ui.hint, 0.f, 1.f);
        if (a > 0.f) {                          // at the start of a level
            ICON(ICON_L, 378.f, 508.f, 54.f, a);
            ICON(ICON_ZOOM_OUT, 430.f, 508.f, 42.f, a);
            ICON(ICON_ZOOM_IN, 530.f, 508.f, 42.f, a);
            ICON(ICON_R, 582.f, 508.f, 54.f, a);
        }
    }
    #undef ICON
    return n;
}

static void read_confirm_button(void) {
    int assign = SCE_SYSTEM_PARAM_ENTER_BUTTON_CROSS;
    if (sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_ENTER_BUTTON, &assign) >= 0)
        pad_ui.swapped = assign == SCE_SYSTEM_PARAM_ENTER_BUTTON_CIRCLE;
}

static bool start_tap(const UiTarget *t) {
    if (!t || tap.left > 0.f) return false;
    tap.x = t->x;
    tap.y = t->y;
    tap.dx = 0.f;
    tap.left = 0.09f;                           // long enough for the press animation
    return true;
}

static void start_swipe(int dir) {              // +1 = next page
    if (tap.left > 0.f) return;
    if (!ptr.pressed) ptr.visible = false;      // the new page starts with its own default
    if (ui_state()->pages == 2) {
        // Planets: a flick would skip some; tapping the neighbour turns by one.
        UiTarget next = { .x = 480.f + 204.f * (float) dir, .y = 318.f };
        start_tap(&next);
        return;
    }
    tap.x = 480.f + 210.f * (float) dir;
    tap.y = 330.f;
    tap.dx = -2600.f * (float) dir;
    tap.left = 0.17f;
}

// Moves the pointer to the closest button in the given direction.
static bool focus_next(int dx, int dy) {
    const UiState *u = ui_state();
    const UiTarget *best = NULL;
    float best_score = 1e9f, from_x = ptr.x, from_y = ptr.y;
    const UiTarget *start = ui_target_for(ICON_CROSS);
    if (!ptr.visible && start && (dx || dy)) {  // move on from the button that shows Cross
        from_x = start->x;
        from_y = start->y;
    } else if (!ptr.visible) {                  // first press: show where we are
        const UiTarget *t = start;
        if (!t) {
            for (int i = 0; i < u->count; i++) {
                float ax = u->targets[i].x - 480.f, ay = u->targets[i].y - 272.f;
                if (ax * ax + ay * ay < best_score) { best_score = ax * ax + ay * ay; t = &u->targets[i]; }
            }
        }
        if (!t) return false;
        ptr.x = t->x; ptr.y = t->y;
        return true;
    }
    for (int i = 0; i < u->count; i++) {
        const UiTarget *t = &u->targets[i];
        float rx = t->x - from_x, ry = t->y - from_y;
        float along = rx * (float) dx + ry * (float) dy;
        float across = fabsf(rx * (float) dy) + fabsf(ry * (float) dx);
        if (along < 8.f) continue;
        float score = along + across * 2.4f;
        if (score < best_score) { best_score = score; best = t; }
    }
    if (!best) return false;
    ptr.x = best->x;
    ptr.y = best->y;
    return true;
}

static void show_pointer(void) { ptr.visible = true; ptr.idle = 0.f; }

static void press_cross(void) {
    const UiState *u = ui_state();
    ptr.on_bird = false;
    if (u->mode == UI_MENU && !ptr.visible) {
        const UiTarget *t = ui_target_for(ICON_CROSS);
        if (!t && u->count == 1) t = &u->targets[0];
        if (start_tap(t)) return;
        if (focus_next(0, 0)) { show_pointer(); return; }
    } else if (u->mode == UI_PLAY && !pointer_on_button()) {
        if (u->bird == BIRD_OFF_SCREEN) {
            ui_show_bird();
            return;
        }
        if (u->bird == BIRD_NONE) {
            // In flight: a short tap for the bird's special move.  Holding would
            // drag the camera away.
            UiTarget middle = { .x = 480.f, .y = 272.f };
            start_tap(&middle);
            return;
        }
        ptr.x = u->bird_x;
        ptr.y = u->bird_y;
        ptr.on_bird = true;
    }
    ptr.pressed = true;
    show_pointer();
}

static void pointer_update(uint32_t buttons, uint32_t pressed, float lx, float ly, float rx, float ry) {
    static SceUInt64 last;
    SceUInt64 now = sceKernelGetProcessTimeWide();
    float dt = last ? clampf((float) (now - last) / 1000000.f, 0.f, 0.034f) : 0.f;
    last = now;

    const UiState *u = ui_state();
    if (u->mode != pad_ui.mode) {
        if (u->mode == UI_PLAY && pad_ui.mode != UI_PLAY) pad_ui.hint = 6.f;
        if (!ptr.pressed) ptr.visible = false;  // another screen: nothing chosen yet
        pad_ui.mode = u->mode;
    }
    if (pad_ui.hint > 0.f) pad_ui.hint -= dt;
    pad_ui.alpha = clampf(pad_ui.alpha + (pad_ui.pad ? 5.f : -5.f) * dt, 0.f, 1.f);

    // In menus the left stick steps like the D-pad and the right one is the pointer.
    static bool stick_held;
    int sx = 0, sy = 0;
    bool step_new = false;
    if (u->mode == UI_MENU && u->count && !ptr.pressed) {
        float need = stick_held ? 0.4f : 0.6f;
        if (fabsf(lx) >= fabsf(ly)) sx = (lx > need) - (lx < -need);
        else sy = (ly > need) - (ly < -need);
        step_new = (sx || sy) && !stick_held;
        stick_held = sx || sy;
        if (stick_held) pad_ui.pad = true;
        lx = rx;
        ly = ry;
        ry = 0.f;
    } else {
        stick_held = fabsf(lx) > 0.4f || fabsf(ly) > 0.4f;      // no step until it is let go
    }
    coord_normalize(&lx, &ly, LEFT_ANALOG_DEADZONE);
    float mag = clampf(sqrtf(lx * lx + ly * ly), 0.f, 1.f);
    if (buttons || mag > 0.f || fabsf(ry) > 0.5f) pad_ui.pad = true;

    if (tap.left > 0.f) {
        tap.left -= dt;
        tap.x = clampf(tap.x + tap.dx * dt, 40.f, 920.f);
    }

    // The planets come up without the pointer of the screen before.
    static int pages_before;
    if (u->pages == 2 && pages_before != 2 && !ptr.pressed) ptr.visible = false;
    pages_before = u->pages;

    if (pressed & SCE_CTRL_CROSS) press_cross();
    if (!(buttons & SCE_CTRL_CROSS) && ptr.pressed) {
        ptr.pressed = false;
        if (ptr.on_bird) ptr.visible = false;   // fired: clear view of the flight
        ptr.on_bird = false;
    }

    // Squared response: small tilts are precise.  Slower still while aiming.
    float speed = (ptr.pressed ? 330.f : 820.f) * mag;
    float dx = lx * speed, dy = ly * speed;
    const uint32_t dpad = SCE_CTRL_LEFT | SCE_CTRL_RIGHT | SCE_CTRL_UP | SCE_CTRL_DOWN;
    int px = ((buttons & SCE_CTRL_RIGHT) != 0) - ((buttons & SCE_CTRL_LEFT) != 0);
    int py = ((buttons & SCE_CTRL_DOWN) != 0) - ((buttons & SCE_CTRL_UP) != 0);
    if (u->mode == UI_MENU && u->count && !ptr.pressed) {
        bool fresh = (pressed & dpad) || step_new;
        if (!px && !py) { px = sx; py = sy; }
        if (px) py = 0;
        pad_ui.repeat -= dt;
        if ((px || py) && (fresh || pad_ui.repeat <= 0.f)) {
            pad_ui.repeat = fresh ? 0.35f : 0.14f;
            // Planets turn, unless the pointer is among the buttons at the bottom.
            if (px && u->pages == 2 && (!ptr.visible || ptr.y < 440.f)) start_swipe(px);
            else if (focus_next(px, py)) show_pointer();
            else if (px && u->pages && fresh) start_swipe(px);
        }
    } else {
        // Aiming: tiny steps.  Otherwise the D-pad belongs to the power-ups.
        float step = ptr.pressed ? 45.f : u->mode == UI_PLAY ? 0.f : 170.f;
        dx += step * (float) px;
        dy += step * (float) py;
    }
    ptr.x = clampf(ptr.x + dx * dt, 0.f, 959.f);
    ptr.y = clampf(ptr.y + dy * dt, 0.f, 543.f);
    if (dx != 0.f || dy != 0.f || ptr.pressed) {
        show_pointer();
    } else if (ptr.visible && u->mode != UI_MENU && (ptr.idle += dt) > 4.f) {    // stays in menus
        ptr.visible = false;
    }

    int zoom = 0;
    if (u->mode == UI_MENU && u->pages) {
        if (pressed & SCE_CTRL_R1) start_swipe(1);
        if (pressed & SCE_CTRL_L1) start_swipe(-1);
    } else {
        if (buttons & SCE_CTRL_R1) zoom++;
        if (buttons & SCE_CTRL_L1) zoom--;
    }
    if (ry < -0.5f) zoom++;
    if (ry > 0.5f) zoom--;
    if (ptr.pressed || tap.left > 0.f) zoom = 0;
    if (zoom != ptr.zoom || !zoom) {
        ptr.spread = 0.f;                       // lift first, then start afresh
        ptr.zoom = zoom;
    } else if (ptr.spread == 0.f) {
        ptr.spread = zoom > 0 ? 70.f : 230.f;
    } else {
        ptr.spread += (float) zoom * 260.f * dt;
        if (ptr.spread < 60.f || ptr.spread > 240.f) ptr.spread = 0.f;
    }
}

// Presses the on-screen button that carries the icon.  False if there is none.
static bool press_icon(int icon) {
    return ptr.pressed ? false : start_tap(ui_target_for(icon));
}

static void add_finger(SceTouchData *t, uint8_t id, float x, float y) {
    if (t->reportNum >= SCE_TOUCH_MAX_REPORT) return;
    SceTouchReport *r = &t->report[t->reportNum++];
    r->id = id;
    r->x = (int16_t) (x * 2.f);
    r->y = (int16_t) (y * 2.f);
}

static void add_button_fingers(SceTouchData *t) {
    if (t->reportNum) {                         // a real finger takes over
        ptr.visible = false;
        ptr.spread = 0.f;
        tap.left = 0.f;
        pad_ui.pad = false;
        return;
    }
    if (tap.left > 0.f) add_finger(t, ID_TAP, tap.x, tap.y);
    else if (ptr.pressed) add_finger(t, ID_POINTER, ptr.x, ptr.y);
    if (ptr.spread > 0.f) {
        // First finger on the right, away from the slingshot.
        add_finger(t, ID_PINCH_A, 480.f + ptr.spread, 272.f - ptr.spread * 0.5f);
        add_finger(t, ID_PINCH_B, 480.f - ptr.spread, 272.f + ptr.spread * 0.5f);
    }
}

// Android pointer ids are small indices (first finger = 0, next = 1, ...) and are
// reused; Fusion only treats pointer 0 as the primary touch.  Vita ids simply
// count up with every new touch, so each finger is given the lowest free slot.
#define MAX_FINGERS 6
static struct { bool down; uint8_t vita_id; float x, y; } fingers[MAX_FINGERS];

void poll_touch() {
    SceTouchData touch;
    if (sceTouchPeek(SCE_TOUCH_PORT_FRONT, &touch, 1) < 0) memset(&touch, 0, sizeof(touch));
    if (touch.reportNum > SCE_TOUCH_MAX_REPORT) touch.reportNum = SCE_TOUCH_MAX_REPORT;
    add_button_fingers(&touch);
    bool seen[MAX_FINGERS] = { false };
    int slot_of[SCE_TOUCH_MAX_REPORT];

    for (unsigned i = 0; i < touch.reportNum; i++) {
        slot_of[i] = -1;
        for (int f = 0; f < MAX_FINGERS; f++) {
            if (fingers[f].down && fingers[f].vita_id == touch.report[i].id) {
                slot_of[i] = f;
                seen[f] = true;
                break;
            }
        }
    }
    // Releases first, so that a lift and a new tap within one frame reuse slot 0.
    for (int f = 0; f < MAX_FINGERS; f++) {
        if (fingers[f].down && !seen[f]) {
            fingers[f].down = false;
            controls_handler_touch(f, fingers[f].x, fingers[f].y, CONTROLS_ACTION_UP);
        }
    }
    for (unsigned i = 0; i < touch.reportNum; i++) {
        float x = (float) touch.report[i].x * 960.f / 1920.f;
        float y = (float) touch.report[i].y * 544.f / 1088.f;
        if (x > 959.f) x = 959.f;
        if (y > 543.f) y = 543.f;
        int f = slot_of[i];
        if (f >= 0) {
            if (fingers[f].x == x && fingers[f].y == y) continue;
            fingers[f].x = x;
            fingers[f].y = y;
            controls_handler_touch(f, x, y, CONTROLS_ACTION_MOVE);
            continue;
        }
        for (f = 0; f < MAX_FINGERS && fingers[f].down; f++) {}
        if (f == MAX_FINGERS) continue;
        fingers[f].down = true;
        fingers[f].vita_id = touch.report[i].id;
        fingers[f].x = x;
        fingers[f].y = y;
        controls_handler_touch(f, x, y, CONTROLS_ACTION_DOWN);
    }
}

static uint32_t old_buttons;

void poll_pad() {
    SceCtrlData pad;
    if (sceCtrlPeekBufferPositiveExt2(0, &pad, 1) < 0) {
        memset(&pad, 0, sizeof(pad));           // treat as released
        pad.lx = pad.ly = pad.rx = pad.ry = 128;
    }
#ifdef ABSPACE_TOUCH_SCRIPT
    pad.buttons |= script_buttons;
    pad.lx = script_stick[0]; pad.ly = script_stick[1];
    pad.rx = script_stick[2]; pad.ry = script_stick[3];
#endif
    if (pad_ui.swapped) {
        uint32_t b = pad.buttons & ~(SCE_CTRL_CROSS | SCE_CTRL_CIRCLE);
        if (pad.buttons & SCE_CTRL_CROSS) b |= SCE_CTRL_CIRCLE;
        if (pad.buttons & SCE_CTRL_CIRCLE) b |= SCE_CTRL_CROSS;
        pad.buttons = b;
    }
    uint32_t pressed = pad.buttons & ~old_buttons;
    old_buttons = pad.buttons;

    static const struct { uint32_t button; int icon; } map[] = {
        { SCE_CTRL_CIRCLE, ICON_CIRCLE }, { SCE_CTRL_SQUARE, ICON_SQUARE }, { SCE_CTRL_TRIANGLE, ICON_TRIANGLE },
        { SCE_CTRL_START, ICON_START }, { SCE_CTRL_SELECT, ICON_SELECT },
        { SCE_CTRL_UP, ICON_UP }, { SCE_CTRL_DOWN, ICON_DOWN }, { SCE_CTRL_LEFT, ICON_LEFT }, { SCE_CTRL_RIGHT, ICON_RIGHT },
    };
    static uint32_t back_from;                  // button now holding the Back key down
    if (back_from && !(pad.buttons & back_from)) {
        controls_handler_key(AKEYCODE_BACK, CONTROLS_ACTION_UP);
        back_from = 0;
    }
    for (unsigned i = 0; i < sizeof(map) / sizeof(*map); i++) {
        if (!(pressed & map[i].button) || press_icon(map[i].icon)) continue;
        if ((map[i].button & (SCE_CTRL_CIRCLE | SCE_CTRL_START)) && !back_from && !ptr.pressed) {
            back_from = map[i].button;
            controls_handler_key(AKEYCODE_BACK, CONTROLS_ACTION_DOWN);
        }
    }

    pointer_update(pad.buttons, pressed, ((float) pad.lx - 128.f) / 128.f, ((float) pad.ly - 128.f) / 128.f,
                   ((float) pad.rx - 128.f) / 128.f, ((float) pad.ry - 128.f) / 128.f);
}
