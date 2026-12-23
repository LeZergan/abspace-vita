/*
 * Copyright (C) 2021      Andy Nguyen
 * Copyright (C) 2021-2022 Rinnegatamante
 * Copyright (C) 2022-2024 Volodymyr Atamanenko
 *
 * This software may be modified and distributed under the terms
 * of the MIT license. See the LICENSE file for details.
 */

#include "utils/init.h"

#include "utils/dialog.h"
#include "utils/glutil.h"
#include "utils/logger.h"
#include "utils/utils.h"
#include "utils/clocks.h"
#include "vita/shortcut.h"

#include <reimpl/controls.h>

#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <stdbool.h>

#include "reimpl/apk.h"

// CRC32 of lib/armeabi-v7a/libAngryBirdsSpace.so in APK 2.2.14 (221400).
#define ABSPACE_SO_CRC32 0xf8638ae6u

#include <psp2/appmgr.h>
#include <psp2/apputil.h>
#include <psp2/kernel/clib.h>
#include <psp2/power.h>
#include <psp2/io/dirent.h>
#include <psp2/io/stat.h>

#include <falso_jni/FalsoJNI.h>
#include <so_util/so_util.h>

// Base address for the Android .so to be loaded at
// Leave a 64 KiB patch arena immediately below the image. 0x99000000 is a
// free, 16 MiB-aligned user address both on Vita and in the test emulator.
#define LOAD_ADDRESS 0x98000000

extern so_module so_mod;

static void ensure_writable_layout(void) {
    sceIoMkdir(DATA_PATH, 0777);
    sceIoMkdir(DATA_PATH "save", 0777);
}

// The player's APK may have any name.  Opens the first one that holds the game.
static bool open_game_apk(char *path, size_t size) {
    SceUID dir = sceIoDopen(DATA_PATH);
    if (dir < 0) return false;
    bool found = false;
    path[0] = 0;
    SceIoDirent d;
    memset(&d, 0, sizeof(d));
    while (!found && sceIoDread(dir, &d) > 0) {
        size_t n = strlen(d.d_name);
        if (n > 4 && d.d_name[0] != '.' && !strcasecmp(d.d_name + n - 4, ".apk")) {
            snprintf(path, size, "%s%s", DATA_PATH, d.d_name);
            found = apk_open(path) && apk_find("lib/armeabi-v7a/libAngryBirdsSpace.so");
            if (!found) apk_close();
        }
        memset(&d, 0, sizeof(d));
    }
    sceIoDclose(dir);
    return found;                               // else path is the last wrong one, or empty
}

void soloader_init_all() {
    sceAppUtilInit(&(SceAppUtilInitParam){}, &(SceAppUtilBootParam){});
    ensure_writable_layout();
    shortcut_poll();

    clocks_apply();   // fixed low clocks, see utils/clocks.h

    // No FIOS cache for the data folder: everything big is streamed from the APK, and
    // that cache's path handling could loop for ever in the middle of a small read.

    if (!module_loaded("kubridge")) {
        l_fatal("kubridge is not loaded.");
        fatal_error("Error: kubridge.skprx is not installed.");
    }
    l_success("kubridge check passed.");

    // Everything comes out of the player's APK, the game's library too.
    gl_preload();
    char apk[300];
    if (!open_game_apk(apk, sizeof(apk))) {
        if (apk[0]) fatal_error("This is not Angry Birds Space 2.2.14 for Android:\n%s", apk);
        fatal_error("Put your Angry Birds Space 2.2.14 APK into\nux0:data/abspace\nand start the game again.");
    }
    gl_init_begin();
    const apk_entry *e = apk_find("lib/armeabi-v7a/libAngryBirdsSpace.so");
    if (e->crc32 != ABSPACE_SO_CRC32) {
        fatal_error("Another version of the game:\n%s\n\nThis port needs Angry Birds Space 2.2.14.", apk);
    }
    void *image = malloc(e->usize);
    if (!image || !apk_extract(e, image, true)) fatal_error("The APK is damaged. Copy it again:\n%s", apk);
    if (so_mem_load(&so_mod, image, e->usize, LOAD_ADDRESS) < 0) {
        l_fatal("SO could not be loaded from APK.");
        fatal_error("The game could not be loaded from\n%s", apk);
    }
    free(image);
    l_success("SO loaded from %s.", apk);
    l_info("SO mapped: load=0x%08x text=0x%08x size=0x%x exidx=0x%08x (%u entries)",
           (unsigned)so_mod.load_addr, (unsigned)so_mod.text_base, (unsigned)so_mod.text_size,
           (unsigned)so_mod.exidx_base, (unsigned)(so_mod.exidx_size / 8));

    so_relocate(&so_mod);
    l_success("SO relocated.");

    resolve_imports(&so_mod);
    l_info("init: resolve_imports returned");
    l_success("SO imports resolved.");
    l_info("init: about to apply patches");

    so_patch();
    l_info("init: so_patch returned");
    l_success("SO patched.");

    so_flush_caches(&so_mod);
    l_success("SO caches flushed.");

    so_initialize(&so_mod);
    l_success("SO initialized.");

    jni_init();
    l_success("FalsoJNI initialized.");

#ifndef NDK_PORT
    controls_init();
    l_success("Controls initialized.");
#endif
}
