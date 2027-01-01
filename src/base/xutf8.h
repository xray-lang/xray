/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xutf8.h - UTF-8 encoding/decoding utilities
 *
 * KEY CONCEPT:
 *   - Decode UTF-8 byte sequence to Unicode codepoint
 *   - Encode Unicode codepoint to UTF-8 byte sequence
 *   - Character-level string operations (length, index, iterate)
 *
 * UTF-8 ENCODING RULES:
 *   U+0000..U+007F     0xxxxxxx                              (1 byte)
 *   U+0080..U+07FF     110xxxxx 10xxxxxx                     (2 bytes)
 *   U+0800..U+FFFF     1110xxxx 10xxxxxx 10xxxxxx            (3 bytes)
 *   U+10000..U+10FFFF  11110xxx 10xxxxxx 10xxxxxx 10xxxxxx   (4 bytes)
 */

#ifndef XUTF8_H
#define XUTF8_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "xdefs.h"
#include "../shared/xr_utf8_core.h"

#define XR_UNICODE_MAX 0x10FFFF
#define XR_UNICODE_INVALID 0xFFFD

// True if cp is a valid Unicode scalar value: in range and not a UTF-16
// surrogate (U+D800..U+DFFF). This is exactly the set `char` may hold.
static inline bool xr_unicode_is_scalar(uint32_t cp) {
    return cp <= XR_UNICODE_MAX && !(cp >= 0xD800 && cp <= 0xDFFF);
}

/* ========== UTF-8 Decode ========== */

// Decode one UTF-8 char to codepoint, returns bytes consumed (1 on error)
XR_FUNC int xr_utf8_decode(const char *str, size_t len, uint32_t *out_cp);

/* ========== UTF-8 Encode ========== */

// Encode codepoint to UTF-8, returns bytes written (0 on invalid)
XR_FUNC int xr_utf8_encode(uint32_t cp, char *out);

/* ========== Validation ========== */

// Diagnose the first malformed UTF-8 subsequence and count valid runes.
XR_FUNC XrUtf8ScanResult xr_utf8_scan_strict(const uint8_t *data, size_t len);
// The callback and context are borrowed; read failure preserves output.
XR_FUNC bool xr_utf8_scan_strict_read(const uint8_t *data, size_t len, XrUtf8ReadByte read,
                                      void *context, XrUtf8ScanResult *output);

// Validate UTF-8 string through the shared strict diagnostic core.
XR_FUNC bool xr_utf8_validate(const char *str, size_t len);

// Check if byte is UTF-8 continuation byte (10xxxxxx)
static inline bool xr_utf8_is_continuation(uint8_t byte) {
    return (byte & 0xC0) == 0x80;
}

#endif  // XUTF8_H
