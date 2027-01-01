/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xr_string_core.h - Runtime-neutral string helper rules shared by VM and AOT
 */

#ifndef XRAY_SHARED_XR_STRING_CORE_H
#define XRAY_SHARED_XR_STRING_CORE_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "xr_utf8_core.h"
/* string->number parsing lives in its own libc-free header so the freestanding
 * profile can share the exact same strict decimal grammar. */
#include "xr_string_parse_core.h"

typedef enum XrStringCoreReplaceKind {
    XR_STRING_CORE_REPLACE_INVALID = 0,
    XR_STRING_CORE_REPLACE_ORIGINAL,
    XR_STRING_CORE_REPLACE_ALLOC
} XrStringCoreReplaceKind;

typedef struct XrStringCoreReplacePlan {
    XrStringCoreReplaceKind kind;
    size_t len;
    size_t count;
} XrStringCoreReplacePlan;

static inline int xr_string_core_utf8_rune_size(unsigned char first_byte) {
    if ((first_byte & 0x80u) == 0x00u)
        return 1;
    if ((first_byte & 0xE0u) == 0xC0u)
        return 2;
    if ((first_byte & 0xF0u) == 0xE0u)
        return 3;
    if ((first_byte & 0xF8u) == 0xF0u)
        return 4;
    return 1;
}

static inline int xr_string_core_utf8_decode(const char *data, size_t len, uint32_t *out_cp) {
    XrUtf8Step step = xr_utf8_core_decode_step((const uint8_t *) data, data ? len : (size_t) 0);
    if (out_cp)
        *out_cp = data && len > 0 ? step.scalar : 0;
    return (int) step.consumed;
}

static inline size_t xr_string_core_utf8_rune_count(const char *data, size_t len) {
    if (!data || len == 0)
        return 0;

    size_t count = 0;
    size_t pos = 0;
    while (pos < len) {
        int size = xr_string_core_utf8_rune_size((unsigned char) data[pos]);
        if (pos + (size_t) size > len) {
            count++;
            break;
        }
        pos += (size_t) size;
        count++;
    }
    return count;
}

static inline bool xr_string_core_utf8_rune_at(const char *data, size_t len, size_t index,
                                               size_t *out_pos) {
    if (!data)
        return false;

    size_t pos = 0;
    size_t char_idx = 0;
    while (pos < len && char_idx < index) {
        int size = xr_string_core_utf8_rune_size((unsigned char) data[pos]);
        if (pos + (size_t) size > len)
            break;
        pos += (size_t) size;
        char_idx++;
    }

    if (char_idx != index || pos >= len)
        return false;

    if (out_pos)
        *out_pos = pos;
    return true;
}

static inline ptrdiff_t xr_string_core_index_of(const char *haystack, size_t haystack_len,
                                                const char *needle, size_t needle_len) {
    if ((!haystack && haystack_len != 0) || (!needle && needle_len != 0))
        return -1;
    if (needle_len == 0)
        return 0;
    if (needle_len > haystack_len)
        return -1;

    if (needle_len == 1) {
        const char *p = (const char *) memchr(haystack, needle[0], haystack_len);
        return p ? (ptrdiff_t) (p - haystack) : -1;
    }

    if (needle_len <= 8) {
        char first = needle[0];
        size_t limit = haystack_len - needle_len;
        for (size_t i = 0; i <= limit;) {
            const char *p = (const char *) memchr(haystack + i, first, limit - i + 1);
            if (!p)
                return -1;
            i = (size_t) (p - haystack);
            if (memcmp(p, needle, needle_len) == 0)
                return (ptrdiff_t) i;
            i++;
        }
        return -1;
    }

    size_t skip[256];
    for (int c = 0; c < 256; c++)
        skip[c] = needle_len;
    for (size_t i = 0; i < needle_len - 1; i++)
        skip[(unsigned char) needle[i]] = needle_len - 1 - i;

    size_t i = 0;
    size_t limit = haystack_len - needle_len;
    while (i <= limit) {
        size_t j = needle_len - 1;
        while (j > 0 && haystack[i + j] == needle[j])
            j--;
        if (j == 0 && haystack[i] == needle[0])
            return (ptrdiff_t) i;
        i += skip[(unsigned char) haystack[i + needle_len - 1]];
    }
    return -1;
}

static inline ptrdiff_t xr_string_core_last_index_of(const char *haystack, size_t haystack_len,
                                                     const char *needle, size_t needle_len) {
    if ((!haystack && haystack_len != 0) || (!needle && needle_len != 0))
        return -1;
    if (needle_len == 0)
        return (ptrdiff_t) haystack_len;
    if (needle_len > haystack_len)
        return -1;

    size_t last_pos = haystack_len - needle_len;
    for (size_t i = last_pos + 1; i > 0; i--) {
        size_t pos = i - 1;
        if (memcmp(haystack + pos, needle, needle_len) == 0)
            return (ptrdiff_t) pos;
    }
    return -1;
}

static inline bool xr_string_core_contains(const char *haystack, size_t haystack_len,
                                           const char *needle, size_t needle_len) {
    return xr_string_core_index_of(haystack, haystack_len, needle, needle_len) >= 0;
}

static inline bool xr_string_core_starts_with(const char *haystack, size_t haystack_len,
                                              const char *prefix, size_t prefix_len) {
    if ((!haystack && haystack_len != 0) || (!prefix && prefix_len != 0))
        return false;
    if (prefix_len > haystack_len)
        return false;
    if (prefix_len == 0)
        return true;
    return memcmp(haystack, prefix, prefix_len) == 0;
}

static inline bool xr_string_core_ends_with(const char *haystack, size_t haystack_len,
                                            const char *suffix, size_t suffix_len) {
    if ((!haystack && haystack_len != 0) || (!suffix && suffix_len != 0))
        return false;
    if (suffix_len > haystack_len)
        return false;
    if (suffix_len == 0)
        return true;
    return memcmp(haystack + haystack_len - suffix_len, suffix, suffix_len) == 0;
}

static inline XrStringCoreReplacePlan
xr_string_core_replace_plan(const char *data, size_t len, const char *old_data, size_t old_len,
                            const char *new_data, size_t new_len, bool replace_all) {
    XrStringCoreReplacePlan out = {XR_STRING_CORE_REPLACE_INVALID, 0, 0};
    if ((!data && len != 0) || (!old_data && old_len != 0) || (!new_data && new_len != 0))
        return out;

    if (old_len == 0 ||
        (old_len == new_len && old_data && new_data && memcmp(old_data, new_data, old_len) == 0)) {
        out.kind = XR_STRING_CORE_REPLACE_ORIGINAL;
        out.len = len;
        return out;
    }

    ptrdiff_t first = xr_string_core_index_of(data, len, old_data, old_len);
    if (first < 0) {
        out.kind = XR_STRING_CORE_REPLACE_ORIGINAL;
        out.len = len;
        return out;
    }

    size_t count = 1;
    if (replace_all) {
        count = 0;
        size_t pos = 0;
        while (pos <= len) {
            ptrdiff_t rel = xr_string_core_index_of(data + pos, len - pos, old_data, old_len);
            if (rel < 0)
                break;
            if (count == SIZE_MAX)
                return out;
            count++;
            pos += (size_t) rel + old_len;
        }
    }

    size_t result_len = len;
    if (new_len >= old_len) {
        size_t delta = new_len - old_len;
        if (delta != 0 && count > (SIZE_MAX - len) / delta)
            return out;
        result_len = len + count * delta;
    } else {
        size_t delta = old_len - new_len;
        if (count > SIZE_MAX / delta)
            return out;
        size_t shrink = count * delta;
        if (shrink > len)
            return out;
        result_len = len - shrink;
    }

    out.kind = XR_STRING_CORE_REPLACE_ALLOC;
    out.len = result_len;
    out.count = count;
    return out;
}

static inline size_t xr_string_core_replace_write(char *out, const char *data, size_t len,
                                                  const char *old_data, size_t old_len,
                                                  const char *new_data, size_t new_len,
                                                  XrStringCoreReplacePlan plan, bool replace_all) {
    if (!out)
        return 0;
    if (plan.kind == XR_STRING_CORE_REPLACE_INVALID)
        return 0;
    if (plan.kind == XR_STRING_CORE_REPLACE_ORIGINAL) {
        if (len != 0)
            memcpy(out, data, len);
        out[len] = '\0';
        return len;
    }

    size_t src_pos = 0;
    size_t dst_pos = 0;
    size_t replaced = 0;
    while (replaced < plan.count) {
        ptrdiff_t rel = xr_string_core_index_of(data + src_pos, len - src_pos, old_data, old_len);
        if (rel < 0)
            break;
        size_t prefix_len = (size_t) rel;
        if (prefix_len != 0) {
            memcpy(out + dst_pos, data + src_pos, prefix_len);
            dst_pos += prefix_len;
        }
        if (new_len != 0) {
            memcpy(out + dst_pos, new_data, new_len);
            dst_pos += new_len;
        }
        src_pos += prefix_len + old_len;
        replaced++;
        if (!replace_all)
            break;
    }
    if (src_pos < len) {
        size_t tail_len = len - src_pos;
        memcpy(out + dst_pos, data + src_pos, tail_len);
        dst_pos += tail_len;
    }
    out[plan.len] = '\0';
    return dst_pos;
}

#endif  // XRAY_SHARED_XR_STRING_CORE_H
