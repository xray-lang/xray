/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xutf8.c - UTF-8 encoding/decoding utilities implementation
 */

#include "xutf8.h"
#include "xchecks.h"
#include <string.h>

/* ========================================================================
 * UTF-8 Decode
 * ======================================================================== */

int xr_utf8_decode(const char *str, size_t len, uint32_t *out_cp) {
    if (!str || len == 0) {
        if (out_cp)
            *out_cp = 0;
        return 0;
    }

    uint8_t b0 = (uint8_t) str[0];
    uint32_t cp;
    int size;

    // Single byte ASCII (0xxxxxxx)
    if ((b0 & 0x80) == 0) {
        cp = b0;
        size = 1;
    }
    // 2 bytes (110xxxxx 10xxxxxx)
    else if ((b0 & 0xE0) == 0xC0) {
        if (len < 2)
            goto invalid;
        uint8_t b1 = (uint8_t) str[1];
        if (!xr_utf8_is_continuation(b1))
            goto invalid;

        cp = ((b0 & 0x1F) << 6) | (b1 & 0x3F);

        // Check overlong encoding
        if (cp < 0x80)
            goto invalid;
        size = 2;
    }
    // 3 bytes (1110xxxx 10xxxxxx 10xxxxxx)
    else if ((b0 & 0xF0) == 0xE0) {
        if (len < 3)
            goto invalid;
        uint8_t b1 = (uint8_t) str[1];
        uint8_t b2 = (uint8_t) str[2];
        if (!xr_utf8_is_continuation(b1) || !xr_utf8_is_continuation(b2))
            goto invalid;

        cp = ((b0 & 0x0F) << 12) | ((b1 & 0x3F) << 6) | (b2 & 0x3F);

        // Check overlong encoding
        if (cp < 0x800)
            goto invalid;
        // Check surrogate pair range (U+D800..U+DFFF)
        if (cp >= 0xD800 && cp <= 0xDFFF)
            goto invalid;
        size = 3;
    }
    // 4 bytes (11110xxx 10xxxxxx 10xxxxxx 10xxxxxx)
    else if ((b0 & 0xF8) == 0xF0) {
        if (len < 4)
            goto invalid;
        uint8_t b1 = (uint8_t) str[1];
        uint8_t b2 = (uint8_t) str[2];
        uint8_t b3 = (uint8_t) str[3];
        if (!xr_utf8_is_continuation(b1) || !xr_utf8_is_continuation(b2) ||
            !xr_utf8_is_continuation(b3))
            goto invalid;

        cp = ((b0 & 0x07) << 18) | ((b1 & 0x3F) << 12) | ((b2 & 0x3F) << 6) | (b3 & 0x3F);

        // Check overlong encoding and range
        if (cp < 0x10000 || cp > XR_UNICODE_MAX)
            goto invalid;
        size = 4;
    } else {
        goto invalid;
    }

    if (out_cp)
        *out_cp = cp;
    return size;

invalid:
    if (out_cp)
        *out_cp = XR_UNICODE_INVALID;
    return 1;  // Skip one invalid byte
}

/* ========================================================================
 * UTF-8 Encode
 * ======================================================================== */

int xr_utf8_encode(uint32_t cp, char *out) {
    if (!out)
        return 0;

    // Single byte ASCII
    if (cp <= 0x7F) {
        out[0] = (char) cp;
        return 1;
    }
    // 2 bytes
    else if (cp <= 0x7FF) {
        out[0] = (char) (0xC0 | (cp >> 6));
        out[1] = (char) (0x80 | (cp & 0x3F));
        return 2;
    }
    // 3 bytes
    else if (cp <= 0xFFFF) {
        // Exclude surrogate pair range
        if (cp >= 0xD800 && cp <= 0xDFFF)
            return 0;

        out[0] = (char) (0xE0 | (cp >> 12));
        out[1] = (char) (0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char) (0x80 | (cp & 0x3F));
        return 3;
    }
    // 4 bytes
    else if (cp <= XR_UNICODE_MAX) {
        out[0] = (char) (0xF0 | (cp >> 18));
        out[1] = (char) (0x80 | ((cp >> 12) & 0x3F));
        out[2] = (char) (0x80 | ((cp >> 6) & 0x3F));
        out[3] = (char) (0x80 | (cp & 0x3F));
        return 4;
    }

    return 0;  // Invalid codepoint
}

/* ========================================================================
 * Validation
 * ======================================================================== */

XrUtf8ScanResult xr_utf8_scan_strict(const uint8_t *data, size_t len) {
    return xr_utf8_core_scan_strict(data, len);
}

bool xr_utf8_validate(const char *str, size_t len) {
    return xr_utf8_scan_strict((const uint8_t *) str, len).error == XR_UTF8_OK;
}

XR_FUNC bool xr_utf8_scan_strict_read(const uint8_t *data, size_t len, XrUtf8ReadByte read,
                                      void *context, XrUtf8ScanResult *output) {
    return xr_utf8_core_scan_strict_read(data, len, read, context, output) != 0;
}
