/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xspelling.h - The known name that is spelled most like an unknown one
 *
 * KEY CONCEPT:
 *   A name is meant when it is the only one that is nearest. Two names that
 *   are equally near, or a near one with other digits, say nothing.
 */
#ifndef XSPELLING_H
#define XSPELLING_H

#include "xdefs.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Starts zeroed. */
typedef struct XrSpelling {
    uint32_t nearest;  /* the number of that name; zero while there is none */
    uint32_t distance;
    bool shared;       /* another name is equally near */
} XrSpelling;

/* Compares one more NAME. NUMBER is that of the caller for it, and not zero;
 * one number can come several times. */
XR_FUNC void xr_spelling_try(XrSpelling *spelling, const char *asked, size_t asked_length, const char *name,
    size_t name_length, uint32_t number);
/* The number of the name that is meant, or zero. */
static inline uint32_t xr_spelling_meant(const XrSpelling *spelling) {
    return spelling->shared ? 0 : spelling->nearest;
}

#endif // XSPELLING_H
