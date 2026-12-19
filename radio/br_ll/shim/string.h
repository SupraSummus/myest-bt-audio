/*
 * The C library's string functions br_ll and the LMP engine call: rvuos's lib/libc.h has the memory ones and strlen,
 * and the three string copies and compares, which it lacks, are here; see radio/README.md.
 */
#ifndef BR_LL_SHIM_STRING_H
#define BR_LL_SHIM_STRING_H
#include "lib/libc.h"

static inline char *strncpy(char *dst, const char *src, size_t n)
{
    size_t i = 0;
    for (; i < n && src[i]; i++) {
        dst[i] = src[i];
    }
    for (; i < n; i++) {
        dst[i] = 0;
    }
    return dst;
}

static inline char *strcpy(char *dst, const char *src)
{
    size_t i = 0;
    for (; src[i]; i++) {
        dst[i] = src[i];
    }
    dst[i] = 0;
    return dst;
}

static inline int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}
#endif
