/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xr_unicode_number.h - Unicode N and L or N for rune methods
 */
#ifndef XR_UNICODE_NUMBER_H
#define XR_UNICODE_NUMBER_H

#include "xr_unicode_letter.h"
#include "xr_unicode_number_data.inc.c"

/* Source numeric literals retain their own decimal-digit grammar. */
static inline bool xr_unicode_rune_is_number(uint32_t cp) {
    if (cp < 128u) return cp - 48u < 10u;
    if (cp > 0x10ffffu) return false;
    uint8_t page = xr_number_page[cp >> 8];
    return ((xr_number_bits[page][(cp >> 3) & 31u] >> (cp & 7u)) & 1u) != 0;
}

static inline bool xr_unicode_rune_is_alphanumeric(uint32_t cp) {
    return xr_unicode_rune_is_letter(cp) || xr_unicode_rune_is_number(cp);
}

#endif // XR_UNICODE_NUMBER_H
