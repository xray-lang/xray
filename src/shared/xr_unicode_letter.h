/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xr_unicode_letter.h - General_Category=L for compile-time and runtime rune values
 */
#ifndef XR_UNICODE_LETTER_H
#define XR_UNICODE_LETTER_H

#include <stdbool.h>
#include <stdint.h>
#include "xr_unicode_letter_data.inc.c"

static inline bool xr_unicode_rune_is_letter(uint32_t cp) {
    if (cp < 128u) return (cp | 32u) - 97u < 26u;
    if (cp > 0x10ffffu) return false;
    uint8_t page = xr_letter_page[cp >> 8];
    return ((xr_letter_bits[page][(cp >> 3) & 31u] >> (cp & 7u)) & 1u) != 0;
}

#endif // XR_UNICODE_LETTER_H
