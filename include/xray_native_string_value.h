/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xray_native_string_value.h - Fixed UTF-8 storage for admitted typed C reads
 *
 * KEY CONCEPT:
 *   A live String borrow exposes bytes and cached lengths directly. The fixed
 *   physical layout grants neither ownership nor permission to mutate storage.
 */
#ifndef XRAY_NATIVE_STRING_VALUE_H
#define XRAY_NATIVE_STRING_VALUE_H
#include "xray_native_managed.h"
#include <stdint.h>
#include <string.h>

typedef struct XrtStringBacking XrtStringBacking;
#ifndef __cplusplus
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4200) /* C11 flexible array member */
#endif
struct XrtStringBacking {
    XrtManagedHeader managed;
    size_t length, runes, capacity;
    _Atomic(uint64_t) cached_hash;
    /* One known scalar boundary: its ordinal above its byte offset, 32 bits
     * each. Strings only grow at the end, so a boundary stays valid. */
    _Atomic(uint64_t) cached_boundary;
    char bytes[];
};
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
/* Copies String bytes into a distinct backing. A run of at most sixteen
 * bytes, the common word or separator appended in a loop, moves as two
 * possibly overlapping words instead of a library call. */
static inline void xrt_string_bytes_copy(unsigned char *to, const unsigned char *from, size_t length) {
    if (length >= 8 && length <= 16) {
        uint64_t head, tail;
        memcpy(&head, from, 8); memcpy(&tail, from + length - 8, 8);
        memcpy(to, &head, 8); memcpy(to + length - 8, &tail, 8);
    } else if (length >= 4 && length < 8) {
        uint32_t head, tail;
        memcpy(&head, from, 4); memcpy(&tail, from + length - 4, 4);
        memcpy(to, &head, 4); memcpy(to + length - 4, &tail, 4);
    } else if (length && length < 4) {
        to[0] = from[0]; to[length / 2] = from[length / 2]; to[length - 1] = from[length - 1];
    } else if (length) {
        memcpy(to, from, length);
    }
}
/* The first sixteen bytes of a suffix appended repeatedly, zero padded. */
static inline void xrt_string_bytes_words(uint64_t words[2], const unsigned char *from, size_t length) {
    words[0] = words[1] = 0;
    memcpy(words, from, length < 16 ? length : 16);
}
/* Appends a suffix captured by xrt_string_bytes_words into an exclusively
 * held backing with room bytes left. With more than sixteen to spare a short
 * suffix is written as both words; the bytes past it stay inside the unused
 * capacity, where the next append or the terminator replaces them. */
static inline void xrt_string_bytes_put(unsigned char *to, size_t room, const uint64_t words[2],
    const unsigned char *from, size_t length) {
    if (length <= 16 && room > 16) memcpy(to, words, 16);
    else xrt_string_bytes_copy(to, from, length);
}
_Static_assert(sizeof(size_t) == 8 && offsetof(XrtStringBacking, length) == 16 &&
    offsetof(XrtStringBacking, runes) == 24 && offsetof(XrtStringBacking, capacity) == 32 &&
    offsetof(XrtStringBacking, cached_hash) == 40 && offsetof(XrtStringBacking, cached_boundary) == 48 &&
    offsetof(XrtStringBacking, bytes) == 56 && sizeof(XrtStringBacking) == 56,
    "String backing has a fixed fifty-six-byte prefix");
#endif
#endif // XRAY_NATIVE_STRING_VALUE_H
