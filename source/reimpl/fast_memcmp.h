#ifndef SOLOADER_FAST_MEMCMP_H
#define SOLOADER_FAST_MEMCMP_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

// The game looks nearly everything up by name: about 9500 memcmp() calls per
// frame in a level.  newlib goes byte by byte for the last bytes, for unaligned
// data and once a difference is found.  ARMv7 loads unaligned words directly, so
// whole words do all of it.
static inline uint32_t load_word(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

static inline int word_order(uint32_t x, uint32_t y) {      // first differing byte decides
    return __builtin_bswap32(x) < __builtin_bswap32(y) ? -1 : 1;
}

static inline int fast_memcmp(const void *a, const void *b, size_t n) {
    const uint8_t *p = (const uint8_t *) a, *q = (const uint8_t *) b;
    if (n >= 4) {
        const uint8_t *last = p + (n - 4);
        ptrdiff_t d = q - p;
        do {
            uint32_t x = load_word(p), y = load_word(p + d);
            if (x != y) return word_order(x, y);
            p += 4;
        } while (p <= last);
        if (p == last + 4) return 0;
        uint32_t x = load_word(last), y = load_word(last + d);      // overlaps equal bytes
        return x == y ? 0 : word_order(x, y);
    }
    for (; n; n--, p++, q++) if (*p != *q) return (int) *p - (int) *q;
    return 0;
}

#endif
