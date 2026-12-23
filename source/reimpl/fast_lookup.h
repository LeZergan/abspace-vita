#ifndef SOLOADER_FAST_LOOKUP_H
#define SOLOADER_FAST_LOOKUP_H

#include "reimpl/fast_memcmp.h"

// Order of two of the game's std::strings (old GNU ABI): data pointer, with the
// length 12 bytes in front of it.  The data is word aligned and at least 4 bytes
// long, so the first word, which nearly always decides, can be read at once.
static inline int string_order(const uint8_t *a, uint32_t an, const uint8_t *b, uint32_t bn) {
    if (a == b) return 0;
    uint32_t n = an < bn ? an : bn, x = load_word(a), y = load_word(b);
    if (x != y) {
        unsigned i = (unsigned) __builtin_ctz(x ^ y) >> 3;
        if (i < n) return word_order(x, y);
    } else if (n > 4) {
        int r = fast_memcmp(a + 4, b + 4, n - 4);
        if (r) return r;
    }
    return (int) (an - bn);
}

// std::string::compare(const char *)
static inline int string_order_c(const uint8_t *a, uint32_t an, const uint8_t *s) {
    for (uint32_t i = 0; i < an; i++) {
        if (!s[i]) return 1;                    // the C string ended first
        if (a[i] != s[i]) return (int) a[i] - (int) s[i];
    }
    return s[an] ? -1 : 0;
}

#endif
