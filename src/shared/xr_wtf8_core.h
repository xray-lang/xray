/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xr_wtf8_core.h - Byte form of host UTF-16 text that may be ill-formed
 *
 * KEY CONCEPT:
 *   Windows admits unpaired surrogates in arguments and environment entries.
 *   Each one keeps its own three-byte form, so no host text is lost and a
 *   UTF-8 validator still refuses exactly the ill-formed entries.
 */
#ifndef XR_WTF8_CORE_H
#define XR_WTF8_CORE_H
#include <stddef.h>
#include <stdint.h>

/* Returns the number of bytes needed. A NULL output only measures; otherwise
 * output holds at least that many bytes. No terminator is written. */
static inline size_t xr_wtf8_from_utf16(const uint16_t *units, size_t count, char *output) {
    size_t used = 0;
    for (size_t i = 0; i < count; ++i) {
        uint32_t code = units[i];
        if (code >= 0xD800 && code <= 0xDBFF && i + 1 < count && units[i + 1] >= 0xDC00 && units[i + 1] <= 0xDFFF)
            code = 0x10000 + ((code - 0xD800) << 10) + (units[++i] - 0xDC00u);
        const size_t size = code < 0x80 ? 1 : code < 0x800 ? 2 : code < 0x10000 ? 3 : 4;
        if (output) {
            static const uint8_t lead[] = {0, 0x00, 0xC0, 0xE0, 0xF0};
            uint8_t *at = (uint8_t *)output + used;
            for (size_t tail = size - 1; tail; --tail, code >>= 6) at[tail] = (uint8_t)(0x80 | (code & 0x3F));
            at[0] = (uint8_t)(lead[size] | code);
        }
        used += size;
    }
    return used;
}
#endif // XR_WTF8_CORE_H
