#include "vita/overlay.h"
#include "preload.h"

#include <stdlib.h>
#include <string.h>
#include <vitaGL.h>
#include <zlib.h>
#include "draw.h"
#include <kubridge.h>
#include <psp2/apputil.h>
#include <psp2/system_param.h>

#include "utils/logger.h"
#include "utils/stats.h"
#include "vita/icons_data.h"
#include "vita/shortcut.h"
#include "vita/vita_lua.h"          // generated from vita.lua by the build
#include "vita/menu_lua.h"          // and from menu.lua

const void *vita_lua_data(const char *asset, unsigned *size) {
    if (strcmp(asset, "data/scripts/RovioShelf.lua") == 0) { *size = sizeof(vita_lua); return vita_lua; }
    if (strcmp(asset, "data/scripts/menu/menu.lua") == 0) { *size = sizeof(menu_lua); return menu_lua; }
    return NULL;
}

// ---- Lua bridge ---------------------------------------------------------------
// Lua 5.1 with 32-bit float numbers, as built into the game.  Only numbers,
// booleans and strings are read straight from the argument slots, so none of the
// library's own (unexported) API functions are needed.
typedef struct TValue { union { float n; int b; const uint8_t *s; } v; int tt; } TValue;
typedef struct lua_State { void *next; uint8_t tt, marked, status, pad; TValue *top, *base; } lua_State;
enum { LUA_TBOOLEAN = 1, LUA_TNUMBER = 3, LUA_TSTRING = 4, LUA_TTABLE = 5 };
typedef int (*lua_CFunction)(lua_State *);

static lua_CFunction original_gcinfo;
static UiState ui[2];               // the script fills one while the other is in use
static int ui_front;
static bool show_bird;

void ui_show_bird(void) { show_bird = true; }

const UiState *ui_state(void) { return &ui[ui_front]; }

const UiTarget *ui_target_for(int icon) {
    const UiState *u = ui_state();
    for (int i = 0; i < u->count; i++) if (u->targets[i].icon == icon) return &u->targets[i];
    return NULL;
}

static float num(lua_State *L, int i) {
    TValue *a = L->base + i;
    if (a >= L->top) return 0.f;
    return a->tt == LUA_TNUMBER ? a->v.n : a->tt == LUA_TBOOLEAN ? (float) a->v.b : 0.f;
}

static int push(lua_State *L, float n) {
    L->top->v.n = n;
    L->top->tt = LUA_TNUMBER;
    L->top++;
    return 1;
}

// gcinfo(op, ...)
//   1 mode, pages             start a new report
//   2 x y hw hh icon ix iy size   one button
//   3 state x y               BirdState; takes effect at once.  Returns 1 if the
//                             camera should go back to the slingshot
//   4                         report complete
//   5 text                    log
//   6 mode, pages             set once the scan has decided
//   7                         returns the console language
//   13 x y                    the credit on the main menu
//   15 table, i               the next key from place i on whose value is not false or
//                             nil, and the place to go on from; nothing at the end
//   16 group                  its sheets are about to be loaded; without one: forget
//   17                        they are still going to be
//   18 -> n                   picture tapped on the LiveArea page, see shortcut.h
static bool seen_menu;
bool overlay_seen_menu(void) { return seen_menu; }

static int bridge(lua_State *L) {
#ifdef ABSPACE_SAMPLER
    extern uint32_t sampler_lua;
    sampler_lua = (uint32_t) (uintptr_t) L;
#endif
    if (L->top == L->base) return original_gcinfo(L);
    if ((int) num(L, 0) == 16 || (int) num(L, 0) == 17) draw_sync();         // these change what is loaded
    UiState *u = &ui[!ui_front];
    bool go_back;
#ifdef ABSPACE_TOUCH_SCRIPT
    static unsigned scan_start;
    STAT(lua_calls, 1);
    if ((int) num(L, 0) == 1) scan_start = STAT_NOW();
    if ((int) num(L, 0) == 4) STAT(lua_us, STAT_NOW() - scan_start);
#endif
    switch ((int) num(L, 0)) {
        case 1:
            u->mode = (UiMode) (int) num(L, 1);
            u->pages = (int) num(L, 2);
            u->bird = ui[ui_front].bird;        // op 3 keeps this one up to date
            u->bird_x = ui[ui_front].bird_x;
            u->bird_y = ui[ui_front].bird_y;
            u->credit_y = 0.f;
            u->count = 0;
            break;
        case 15: {
            typedef struct { TValue val, key; void *next; } Node;
            if (L->base + 1 >= L->top || L->base[1].tt != LUA_TTABLE) break;
            const uint8_t *t = L->base[1].v.s;
            const Node *node = *(const Node *const *) (t + 16);
            for (int i = (int) num(L, 2), n = 1 << t[7]; i < n; i++) {
                const TValue *v = &node[i].val;
                if (node[i].key.tt != LUA_TSTRING || v->tt == 0 || (v->tt == LUA_TBOOLEAN && !v->v.b)) continue;
                *L->top++ = node[i].key;
                push(L, (float) (i + 1));
                return 2;
            }
            break;
        }
        case 16:
            if (L->base + 1 < L->top && L->base[1].tt == LUA_TSTRING) preload_group((const char *) L->base[1].v.s + 16);
            else preload_groups_end();
            break;
        case 17:
            preload_groups_keep();
            break;
        case 18:
            return push(L, (float) shortcut_take());
        case 13:
            u->credit_x = num(L, 1);
            u->credit_y = num(L, 2);
            break;
        case 2:
            if (u->count < UI_MAX_TARGETS) {
                UiTarget *t = &u->targets[u->count++];
                t->x = num(L, 1); t->y = num(L, 2); t->hw = num(L, 3); t->hh = num(L, 4);
                t->icon = (int) num(L, 5);
                t->ix = num(L, 6); t->iy = num(L, 7); t->size = num(L, 8);
            }
            break;
        case 3:
            u = &ui[ui_front];                  // applies to this very frame
            u->bird = (BirdState) (int) num(L, 1);
            u->bird_x = num(L, 2);
            u->bird_y = num(L, 3);
            go_back = show_bird && u->bird == BIRD_OFF_SCREEN;
            show_bird = false;
            return push(L, go_back ? 1.f : 0.f);
        case 7: {
            int lang = SCE_SYSTEM_PARAM_LANG_ENGLISH_US;
            sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_LANG, &lang);
            return push(L, (float) lang);
        }
        case 4:
            seen_menu = true;
            ui_front = !ui_front;
            break;
        case 6:
            u->mode = (UiMode) (int) num(L, 1);
            u->pages = (int) num(L, 2);
            break;
        case 5:
            if (L->base + 1 < L->top && L->base[1].tt == LUA_TSTRING)
                l_info("vita.lua: %s", (const char *) L->base[1].v.s + 16);   // after the TString header
            break;
#ifdef ABSPACE_TOUCH_SCRIPT
        // Level tour, see tour.lua: 8 settings and time, 9 touch, 10 log a level.
        case 8: {
            extern float script_tour[3];
            int k = (int) num(L, 1);
#ifdef ABSPACE_TOUR
            if (k == 4) return push(L, 1.f);
#else
            if (k == 4) return push(L, 0.f);
#endif
            return push(L, k < 3 ? script_tour[k] : (float) (sceKernelGetProcessTimeWide() / 1000) / 1000.f);
        }
        case 9: {
            extern void script_touch(int event, float x, float y);
            script_touch((int) num(L, 1), num(L, 2), num(L, 3));
            break;
        }
        case 10: {
            extern void stats_level(const char *name);
            bool text = L->base + 1 < L->top && L->base[1].tt == LUA_TSTRING;
            stats_level(text ? (const char *) L->base[1].v.s + 16 : NULL);
            break;
        }
        // Particle timing: 11 mode starts (0 new, 1 original, 2 compare both), 12 n text ends.
        case 11: {
            extern int particles_original, particles_check;
            particles_original = num(L, 1) == 1.f;
            particles_check = num(L, 1) == 2.f;
            scan_start = STAT_NOW();
            break;
        }
        case 14: {
            extern int lua_fast_off;
            lua_fast_off = (int) num(L, 1);
            return push(L, (float) (sceKernelGetProcessTimeWide() & 0x7fffff));
        }
        case 12:
            l_info("BENCH %s: %.1f us each", (const char *) L->base[2].v.s + 16, (double) (STAT_NOW() - scan_start) / num(L, 1));
            break;
#endif
    }
    return 0;
}

void lua_bridge_install(so_module *mod) {
    // The base library is registered from a { name, function } table.  Find the
    // entry by its name so that no address is hard-coded.
    for (int s = 0; s < mod->n_data; s++) {
        uint32_t *p = (uint32_t *) mod->data_base[s], *end = p + mod->data_size[s] / 4 - 1;
        for (; p < end; p++) {
            if (p[0] < mod->text_base || p[0] > mod->text_base + mod->text_size - 8) continue;
            if (p[1] < mod->text_base || p[1] >= mod->text_base + mod->text_size) continue;
            if (memcmp((const void *) p[0], "gcinfo", 7) != 0) continue;
            original_gcinfo = (lua_CFunction) p[1];
            uint32_t fn = (uint32_t) (uintptr_t) bridge;
            draw_harmless = fn;
            so_write(&p[1], &fn, sizeof(fn));
            l_success("Lua bridge installed at %p", p);
            return;
        }
    }
    l_warn("Lua bridge: base library table not found; no button icons");
}

// ---- Icon atlas -----------------------------------------------------------------
static GLuint icon_program, icon_texture;
static GLint icon_sampler;
#define MAX_QUADS 48
static float icon_pos[MAX_QUADS * 6][3], icon_uv[MAX_QUADS * 6][2];

static GLuint compile(GLenum type, const char *src) {
    GLuint sh = glCreateShader(type);
    glShaderSource(sh, 1, &src, NULL);
    glCompileShader(sh);
    return sh;
}

// Unpacks the atlas.  The key to the icons is made from the credit's pixels.
static bool unpack(uint8_t *pixels) {
    const uLongf split = ICONS_W * (ICONS_H - CREDIT_H) * 4;
    uLongf size = ICONS_W * CREDIT_H * 4;
    if (uncompress(pixels + split, &size, credit_z, sizeof(credit_z)) != Z_OK) return false;
    uint32_t key = 0x811c9dc5u;
    const uint32_t *w = (const uint32_t *) (pixels + split);
    for (unsigned i = 0; i < size / 4; i++) key = (key ^ w[i]) * 0x01000193u;
    uint8_t *z = malloc(sizeof(icons_x));
    if (!z) return false;
    for (unsigned i = 0; i < sizeof(icons_x); i++) {
        key ^= key << 13; key ^= key >> 17; key ^= key << 5;
        z[i] = icons_x[i] ^ (uint8_t) key;
    }
    size = split;
    int ok = uncompress(pixels, &size, z, sizeof(icons_x));
    free(z);
    return ok == Z_OK && size == split;
}

void overlay_icons_init(void) {
    if (icon_program) return;
    icon_program = glCreateProgram();
    glAttachShader(icon_program, compile(GL_VERTEX_SHADER,
        "attribute vec3 aPos; attribute vec2 aUv; varying vec2 vUv; varying float vAlpha;\n"
        "void main() { gl_Position = vec4(aPos.xy, 0.0, 1.0); vUv = aUv; vAlpha = aPos.z; }\n"));
    glAttachShader(icon_program, compile(GL_FRAGMENT_SHADER,
        "precision mediump float; varying vec2 vUv; varying float vAlpha; uniform sampler2D uTex;\n"
        "void main() { gl_FragColor = texture2D(uTex, vUv) * vAlpha; }\n"));
    glBindAttribLocation(icon_program, 0, "aPos");
    glBindAttribLocation(icon_program, 1, "aUv");
    glLinkProgram(icon_program);
    GLint ok = 0;
    glGetProgramiv(icon_program, GL_LINK_STATUS, &ok);
    icon_sampler = glGetUniformLocation(icon_program, "uTex");

    void *pixels = malloc(ICONS_W * ICONS_H * 4);
    if (!ok || !pixels || !unpack(pixels)) {
        l_error("icon atlas could not be loaded");
        free(pixels);
        return;
    }
    GLint unit = 0, bound = 0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &unit);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
    glGenTextures(1, &icon_texture);
    glBindTexture(GL_TEXTURE_2D, icon_texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ICONS_W, ICONS_H, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, bound);
    glActiveTexture(unit);
    free(pixels);
}

// Place in the atlas (tools/make_icons.py): column, row, width in cells.
static const unsigned char icon_cell[ICON_COUNT][3] = {
    [ICON_CROSS] = {0,0,1}, [ICON_CIRCLE] = {1,0,1}, [ICON_SQUARE] = {2,0,1}, [ICON_TRIANGLE] = {3,0,1},
    [ICON_L] = {4,0,1}, [ICON_R] = {5,0,1},
    [ICON_UP] = {6,0,1}, [ICON_DOWN] = {7,0,1}, [ICON_LEFT] = {6,1,1}, [ICON_RIGHT] = {7,1,1},
    [ICON_ZOOM_OUT] = {0,1,1}, [ICON_ZOOM_IN] = {1,1,1}, [ICON_START] = {2,1,2}, [ICON_SELECT] = {4,1,2},
    [ICON_CREDIT] = {0,2,8},
};

// black: the first quad paints its whole area black.
static void draw_quads(const OverlayQuad *q, int n, bool black) {
    int v = 0;
    if (!icon_texture || !n) return;
    for (int i = 0; i < n; i++) {
        const unsigned char *cell = icon_cell[q[i].icon];
        float wide = cell[2], h = q[i].size * 0.5f;
        float u0 = (float) cell[0] / 8.f, v0 = (float) cell[1] / 3.f;
        static const float corner[6][2] = { {0,0}, {0,1}, {1,1}, {1,1}, {1,0}, {0,0} };
        for (int k = 0; k < 6; k++, v++) {
            icon_pos[v][0] = (q[i].x + (corner[k][0] * 2.f - 1.f) * h * wide) / 480.f - 1.f;
            icon_pos[v][1] = 1.f - (q[i].y - h + corner[k][1] * q[i].size) / 272.f;
            icon_uv[v][0] = u0 + corner[k][0] * wide / 8.f;
            icon_uv[v][1] = v0 + corner[k][1] / 3.f;
            icon_pos[v][2] = q[i].alpha;
        }
    }
    GLint unit = 0, bound = 0;
    glGetIntegerv(GL_ACTIVE_TEXTURE, &unit);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
    glBindTexture(GL_TEXTURE_2D, icon_texture);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);        // premultiplied
    glUseProgram(icon_program);
    glUniform1i(icon_sampler, 0);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, icon_pos);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 0, icon_uv);
    if (black) {
        glBlendFunc(GL_ZERO, GL_ZERO);
        glDrawArrays(GL_TRIANGLES, 0, 6);
        glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    }
    if (v > (black ? 6 : 0)) glDrawArrays(GL_TRIANGLES, black ? 6 : 0, v - (black ? 6 : 0));
    glBindTexture(GL_TEXTURE_2D, bound);
    glActiveTexture(unit);
}

void overlay_icons_draw(void) {
    OverlayQuad q[MAX_QUADS];
    int n = controls_icons(q, MAX_QUADS - 1);
    const UiState *u = ui_state();
    if (u->credit_y > 0.f) q[n++] = (OverlayQuad) { u->credit_x, u->credit_y, 32.f, 1.f, ICON_CREDIT };
    draw_quads(q, n, false);
}

void overlay_credit_screen(float alpha) {
    const OverlayQuad q[2] = { { 480.f, 272.f, 960.f, 1.f, ICON_CROSS }, { 480.f, 272.f, 64.f, alpha, ICON_CREDIT } };
    glEnable(GL_BLEND);
    draw_quads(q, 2, true);
    glBlendFunc(GL_ONE, GL_ZERO);
    glDisable(GL_BLEND);
    glDisableVertexAttribArray(0);
    glDisableVertexAttribArray(1);
    glUseProgram(0);
}
