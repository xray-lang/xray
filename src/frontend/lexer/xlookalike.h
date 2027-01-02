/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlookalike.h - Characters that are taken for those of the language
 *
 * KEY CONCEPT:
 *   A name may hold letters of any script, so a comma from a Chinese keyboard
 *   would silently become a part of one. Such a character, and one that nobody
 *   can see, stands only in a string or a comment.
 */
#ifndef XLOOKALIKE_H
#define XLOOKALIKE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../../base/xdefs.h"

enum { XR_LOOKALIKE_TEXT = 128 };

typedef struct XrLookalike {
    uint32_t code;
    int length; /* of the character in bytes */
    bool seen;  /* false for a space and for what has no shape at all */
    const char *replacement; /* what was meant, empty to take it out, or NULL when that is not certain */
} XrLookalike;

/* Whether the text begins with such a character. */
XR_FUNC bool xr_lookalike_at(const char *text, const char *end, XrLookalike *output);
XR_FUNC void xr_lookalike_message(const XrLookalike *found, const char *text, char output[XR_LOOKALIKE_TEXT]);

#endif  // XLOOKALIKE_H
