/*
 * Copyright (C) 2021      Andy Nguyen
 * Copyright (C) 2022      Rinnegatamante
 * Copyright (C) 2022-2023 Volodymyr Atamanenko
 *
 * This software may be modified and distributed under the terms
 * of the MIT license. See the LICENSE file for details.
 */

#include "reimpl/mem.h"
#include "reimpl/fast_memcmp.h"
#include "utils/logger.h"
#include "utils/stats.h"

#include <string.h>
#include <malloc.h>
#include <psp2/kernel/clib.h>

int memcmp_soloader(const void *a, const void *b, size_t n) {
#ifdef ABSPACE_CHECKS
    size_t same = 0;
    while (same < n && ((const char *) a)[same] == ((const char *) b)[same]) same++;
    STAT(cmp_bytes, n);
    STAT(cmp_same, same);
#endif
    return fast_memcmp(a, b, n);
}

void *sceClibMemclr(void *dst, size_t len) {
    return sceClibMemset(dst, 0, len);
}

void *mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offs) {
    l_warn("mmap(%p, %i, %i, %i, %i, %li) -> host heap", addr, length, prot, flags, fd, offs);

    if (length <= 0) {
        return MAP_FAILED;
    }
    void *ret = calloc(1, length);
    return ret ? ret : MAP_FAILED;
}

int munmap(void *addr, size_t length) {
    if (addr) free(addr);
    return 0;
}
