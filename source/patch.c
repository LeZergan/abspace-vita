/*
 * Copyright (C) 2023 Volodymyr Atamanenko
 *
 * This software may be modified and distributed under the terms
 * of the MIT license. See the LICENSE file for details.
 */

/**
 * @file  patch.c
 * @brief Patching some of the .so internal functions or bridging them to native
 *        for better compatibility.
 */

#include <kubridge.h>
#include <so_util/so_util.h>
#include <stdio.h>
#include <string.h>
#include <vitasdk.h>

#ifdef __cplusplus
extern "C"
{
#endif
	extern so_module so_mod;
#ifdef __cplusplus
};
#endif

#define SCE_KERNEL_MEMBLOCK_TYPE_USER_RX (0x0C20D050)

#include "draw.h"
#include "utils/logger.h"
#include "utils/dialog.h"
#include "reimpl/sys.h"
#include <stdbool.h>
#include "vita/overlay.h"
#include "lookup.h"
#include "lua_fast.h"
#include "preload.h"
#include "particles.h"
#include "physics.h"

void __kuser_memory_barrier(void) {
	__sync_synchronize();
}

// Android's two helpers live at fixed addresses that a Vita does not map.  The library
// calls them through literals, which are pointed straight at our own functions here.
void kuser_patch(void) {
	const uint32_t barrier = (uint32_t)(uintptr_t)__kuser_memory_barrier;
	const uint32_t cmpxchg = (uint32_t)(uintptr_t)__atomic_cmpxchg;
	int n = 0;
	for (uint32_t *a = (uint32_t *)so_mod.text_base, *end = a + so_mod.text_size / 4; a < end; a++) {
		if (*a == 0xFFFF0FC0) so_write(a, &cmpxchg, 4);
		else if (*a == 0xFFFF0FA0) so_write(a, &barrier, 4);
		else continue;
		n++;
	}
	l_info("kuser_patch: %d addresses", n);
}

void so_patch(void) {
	kuser_patch();
	lua_bridge_install(&so_mod);
	lookup_install(&so_mod);
	lua_fast_install(&so_mod);
	particles_install(&so_mod);
	physics_install(&so_mod);
	step_install(&so_mod);
	sprites_install(&so_mod);
	binding_install(&so_mod);
#ifdef ABSPACE_GL_THREAD
	flush_install(&so_mod);
	draw_install(&so_mod);
#endif
	preload_install(&so_mod);
	// Sample hook with symbol name
	// hook_addr((uintptr_t)so_symbol(&so_mod, "_ZN6glitch2os7Printer5printEPKcz"), (uintptr_t)&hookedFunction);
	// Or with offset
	// hook_addr((uintptr_t)so_mod.text_base + 0xdeadbabe, (uintptr_t)&hookedFunction);
	// If you use SO_CONTINUE, define a so_hook before the function and assign to it
	// function_hook = hook_addr(...);
}
