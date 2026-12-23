#ifndef SOLOADER_FAST_SINCOS_H
#define SOLOADER_FAST_SINCOS_H

#include <math.h>
#include <stdint.h>
#include <string.h>

// sinf() and cosf() after FreeBSD's msun, which is also what Android's C library
// uses: a double precision polynomial, so practically always correctly rounded.
// newlib's versions do the same job in single precision with several steps.
static inline double sc_reduce(float x, int *quadrant) {
    double d = x, k = d * 6.36619772367581382433e-01;
    int n = (int) (k + (k < 0 ? -0.5 : 0.5));
    *quadrant = n;
    return (d - n * 1.57079631090164184570e+00) - n * 1.58932547735281966916e-08;
}

static inline float sc_sin(double x) {
    double z = x * x, w = z * z, s = z * x;
    return (float) ((x + s * (-0x15555554cbac77.0p-55 + z * 0x111110896efbb2.0p-59))
                    + s * w * (-0x1a00f9e2cae774.0p-65 + z * 0x16cd878c3b46a7.0p-71));
}

static inline float sc_cos(double x) {
    double z = x * x, w = z * z;
    return (float) (((1.0 + z * -0x1ffffffd0c5e81.0p-54) + w * 0x155553e1053a42.0p-57)
                    + (w * z) * (-0x16c087e80f1e27.0p-62 + z * 0x199342e0ee5069.0p-68));
}

static inline uint32_t sc_magnitude(float x) {
    uint32_t v;
    memcpy(&v, &x, 4);
    return v & 0x7fffffffu;
}

static inline float fast_sinf(float x) {
    uint32_t m = sc_magnitude(x);
    if (m > 0x49800000u) return sinf(x);        // beyond 2^20, infinity, NaN
    if (m < 0x39800000u) return x;              // below 2^-12
    int n;
    double r = sc_reduce(x, &n);
    float v = n & 1 ? sc_cos(r) : sc_sin(r);
    return n & 2 ? -v : v;
}

static inline float fast_cosf(float x) {
    if (sc_magnitude(x) > 0x49800000u) return cosf(x);
    int n;
    double r = sc_reduce(x, &n);
    float v = n & 1 ? sc_sin(r) : sc_cos(r);
    return (n + 1) & 2 ? -v : v;
}

// Both at once, for the price of one reduction.
static inline void fast_sincosf(float x, float *s, float *c) {
    const uint32_t m = sc_magnitude(x);
    if (m > 0x49800000u) { *s = sinf(x); *c = cosf(x); return; }
    int n;
    const double r = sc_reduce(x, &n);
    const float vs = sc_sin(r), vc = sc_cos(r);
    const float a = n & 1 ? vc : vs, b = n & 1 ? vs : vc;
    *s = m < 0x39800000u ? x : n & 2 ? -a : a;
    *c = (n + 1) & 2 ? -b : b;
}

#endif
