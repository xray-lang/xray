/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xr_text_kernel.h - Shared typed text kernel for canonical string and rune
 * values
 *
 * One implementation of the library-style value semantics that CoreSpec
 * assigns to `string` and `rune`: strict UTF-8 admission, Unicode scalar
 * admission, canonical display rendering, byte-lexicographic comparison,
 * concatenation sizing and typed output-group assembly.  The reference
 * evaluator, the program VM and generated pure-AOT C all consume this same
 * text, so no executor carries a second copy of these rules.
 *
 * The file is portable C11, header-only, allocation-free and self-contained:
 * generated C embeds it with the shared float formatter; guarded project includes
 * are resolved before embedding. It must not define non-static symbols outside the xr_text_
 * prefix.  Every function is a `static inline` that tolerates being unused,
 * so an executor that needs only part of the surface compiles warning-free
 * under -Wall -Wextra -Werror and /W4 /WX.
 */

#ifndef XR_TEXT_KERNEL_H
#define XR_TEXT_KERNEL_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Generated C compiles this text in its main translation unit with every
 * warning fatal; clang reports an unused `static inline` there, so the
 * GNU-compatible spelling carries the unused attribute and MSVC keeps plain
 * C. */
#if defined(__GNUC__) || defined(__clang__)
#define XR_TEXT_KERNEL_FUNCTION static inline __attribute__((unused))
#else
#define XR_TEXT_KERNEL_FUNCTION static inline
#endif

/* Largest Unicode scalar value. */
#define XR_TEXT_RUNE_MAX UINT32_C(0x10FFFF)
/* Bytes needed by the widest canonical i64 rendering ("-9223372036854775808"). */
#define XR_TEXT_I64_DISPLAY_MAX 20u
#define XR_TEXT_U64_DISPLAY_MAX 20u
/* Bytes needed by the widest UTF-8 encoding of one scalar value. */
#define XR_TEXT_RUNE_UTF8_MAX 4u

/* A scalar value is any code point outside the UTF-16 surrogate range. */
XR_TEXT_KERNEL_FUNCTION int xr_text_rune_is_scalar(uint64_t value) {
    return value <= XR_TEXT_RUNE_MAX && (value < UINT32_C(0xD800) || value > UINT32_C(0xDFFF));
}

/* The caller has already admitted strict UTF-8. Count leading bytes once
 * at construction; execution-private immutable carriers cache this value. */
XR_TEXT_KERNEL_FUNCTION size_t xr_text_scalar_count(const uint8_t *bytes, size_t size) {
    size_t count = 0u;
    for (size_t index = 0u; index < size; ++index)
        count += (bytes[index] & UINT8_C(0xC0)) != UINT8_C(0x80) ? 1u : 0u;
    return count;
}

/* Number of bytes in one eight-byte word that begin a scalar. */
XR_TEXT_KERNEL_FUNCTION size_t xr_text_word_scalars(const uint8_t *bytes) {
    uint64_t word;
    memcpy(&word, bytes, sizeof(word));
    uint64_t tails = (word >> 7) & ~(word >> 6) & UINT64_C(0x0101010101010101);
    return 8u - (size_t)((tails * UINT64_C(0x0101010101010101)) >> 56);
}

/* Offset of the scalar `count` places after the one at `offset`, or `size`
 * past the last one. The bytes are admitted UTF-8 and `offset` is a boundary. */
XR_TEXT_KERNEL_FUNCTION size_t xr_text_scalar_forward(const uint8_t *bytes, size_t size, size_t offset, size_t count) {
    while (count >= 8u && size - offset >= 8u) {
        count -= xr_text_word_scalars(bytes + offset);
        offset += 8u;
    }
    for (; offset < size; ++offset)
        if ((bytes[offset] & UINT8_C(0xC0)) != UINT8_C(0x80) && !count--) break;
    return offset;
}

/* Offset of the scalar `count` places before the boundary `offset`. The last
 * scalar is always found byte by byte, so the result begins a scalar. */
XR_TEXT_KERNEL_FUNCTION size_t xr_text_scalar_backward(const uint8_t *bytes, size_t offset, size_t count) {
    while (count > 8u && offset >= 8u) {
        offset -= 8u;
        count -= xr_text_word_scalars(bytes + offset);
    }
    while (count && offset)
        if ((bytes[--offset] & UINT8_C(0xC0)) != UINT8_C(0x80)) --count;
    return offset;
}

/* Convert a half-open scalar range in already-admitted UTF-8 to byte offsets.
 * Offsets avoid pointer arithmetic on an empty NULL-backed string. Outputs
 * remain zero on failure; allocation and publication belong to the caller. */
XR_TEXT_KERNEL_FUNCTION int xr_text_scalar_range(const uint8_t *bytes, size_t size,
                                                 int64_t start, int64_t end,
                                                 size_t *offset, size_t *length) {
    if (!offset || !length)
        return 0;
    *offset = 0u;
    *length = 0u;
    if ((!bytes && size != 0u) || start < 0 || end < start)
        return 0;
    size_t cursor = 0u, ordinal = 0u, first = 0u;
    for (;;) {
        if ((uint64_t)ordinal == (uint64_t)start)
            first = cursor;
        if ((uint64_t)ordinal == (uint64_t)end) {
            *offset = first;
            *length = cursor - first;
            return 1;
        }
        if (cursor == size)
            return 0;
        ++cursor;
        while (cursor < size && (bytes[cursor] & UINT8_C(0xC0)) == UINT8_C(0x80))
            ++cursor;
        ++ordinal;
    }
}

/* Both signed and unsigned display use one magnitude conversion. A null
 * output only measures; the largest unsigned value never crosses int64_t. */
XR_TEXT_KERNEL_FUNCTION size_t xr_text_display_u64(uint64_t value, uint8_t *out) {
    uint8_t reverse[XR_TEXT_U64_DISPLAY_MAX];
    size_t count = 0u;
    size_t cursor = 0u;
    do {
        reverse[count++] = (uint8_t) ('0' + (unsigned) (value % UINT64_C(10)));
        value /= UINT64_C(10);
    } while (value != 0u);
    while (count != 0u) {
        --count;
        if (out)
            out[cursor] = reverse[count];
        ++cursor;
    }
    return cursor;
}

XR_TEXT_KERNEL_FUNCTION size_t xr_text_display_i64(int64_t value, uint8_t *out) {
    uint64_t magnitude = value < 0 ? UINT64_C(0) - (uint64_t) value : (uint64_t) value;
    size_t prefix = value < 0 ? 1u : 0u;
    if (prefix && out)
        out[0] = (uint8_t) '-';
    return prefix + xr_text_display_u64(magnitude, out ? out + prefix : NULL);
}

/* Encodes one scalar value as UTF-8; returns the byte count, or zero for a
 * value that is not a scalar value.  A null output only measures. */
XR_TEXT_KERNEL_FUNCTION size_t xr_text_encode_rune(uint32_t rune, uint8_t *out) {
    if (!xr_text_rune_is_scalar(rune))
        return 0u;
    if (rune < 0x80u) {
        if (out)
            out[0] = (uint8_t) rune;
        return 1u;
    }
    if (rune < 0x800u) {
        if (out) {
            out[0] = (uint8_t) (0xC0u | (rune >> 6));
            out[1] = (uint8_t) (0x80u | (rune & 0x3Fu));
        }
        return 2u;
    }
    if (rune < 0x10000u) {
        if (out) {
            out[0] = (uint8_t) (0xE0u | (rune >> 12));
            out[1] = (uint8_t) (0x80u | ((rune >> 6) & 0x3Fu));
            out[2] = (uint8_t) (0x80u | (rune & 0x3Fu));
        }
        return 3u;
    }
    if (out) {
        out[0] = (uint8_t) (0xF0u | (rune >> 18));
        out[1] = (uint8_t) (0x80u | ((rune >> 12) & 0x3Fu));
        out[2] = (uint8_t) (0x80u | ((rune >> 6) & 0x3Fu));
        out[3] = (uint8_t) (0x80u | (rune & 0x3Fu));
    }
    return 4u;
}

/* Unsigned byte lexicographic order, which equals Unicode scalar order for
 * valid UTF-8; a proper prefix orders first.  Returns -1, 0 or 1. */
XR_TEXT_KERNEL_FUNCTION int xr_text_compare(const uint8_t *left, size_t left_size,
                                            const uint8_t *right, size_t right_size) {
    size_t common = left_size < right_size ? left_size : right_size;
    int order = common == 0u ? 0 : memcmp(left, right, common);
    if (order != 0)
        return order < 0 ? -1 : 1;
    if (left_size == right_size)
        return 0;
    return left_size < right_size ? -1 : 1;
}

#endif /* XR_TEXT_KERNEL_H */
