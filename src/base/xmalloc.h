/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xmalloc.h - Memory allocator abstraction (system malloc or mimalloc)
 *
 * KEY CONCEPT:
 *   Unified malloc interface with optional mimalloc backend.
 */

#ifndef XMALLOC_H
#define XMALLOC_H

#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include "xdefs.h"

/* ========== Backend Selection ========== */

#ifdef XR_USE_MIMALLOC
#include <mimalloc.h>
#define xr_malloc(size) mi_malloc(size)
#define xr_calloc(count, size) mi_calloc(count, size)
#define xr_realloc(ptr, size) mi_realloc(ptr, size)
#define xr_free(ptr) mi_free(ptr)
#else
#include <stdlib.h>
#define xr_malloc(size) malloc(size)
#define xr_calloc(count, size) calloc(count, size)
#define xr_realloc(ptr, size) realloc(ptr, size)
#define xr_free(ptr) free(ptr)
#endif

static inline char *xr_strdup(const char *s) {
    if (!s)
        return NULL;
    size_t len = strlen(s);
    char *copy = (char *) xr_malloc(len + 1);
    if (copy)
        memcpy(copy, s, len + 1);
    return copy;
}

static inline char *xr_strndup(const char *s, size_t n) {
    if (!s)
        return NULL;
    // Match strndup semantics: copy at most n bytes, stop at NUL.
    size_t len = 0;
    while (len < n && s[len])
        len++;
    char *copy = (char *) xr_malloc(len + 1);
    if (copy) {
        memcpy(copy, s, len);
        copy[len] = '\0';
    }
    return copy;
}

#endif  // XMALLOC_H
