/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xspelling.c - The known name that is spelled most like an unknown one
 */
#include "xspelling.h"
#include "xchecks.h"
#include "xutf8.h"

#include <string.h>

enum { SPELLING_LENGTH = 64 }; /* characters; nobody mistypes a longer name alone */

typedef struct SpelledName {
    uint32_t characters[SPELLING_LENGTH], count;
    bool capital; /* starts like a type, and not like a value */
} SpelledName;

static bool spelled_name(const char *bytes, size_t length, SpelledName *output) {
    output->count = 0;
    output->capital = length && bytes[0] >= 'A' && bytes[0] <= 'Z';
    for (size_t at = 0; at < length;) {
        uint32_t code = 0;
        const int size = xr_utf8_decode(bytes + at, length - at, &code);
        if (size <= 0 || output->count == SPELLING_LENGTH) return false;
        output->characters[output->count++] = code >= 'A' && code <= 'Z' ? code + ('a' - 'A') : code;
        at += (size_t) size;
    }
    return output->count > 0;
}
/* `Local` is a type and `local` a value, and no mistake. `rAray` starts with
 * the letters of `Array` in the wrong order. */
static bool other_kind(const SpelledName *a, const SpelledName *b) {
    const bool exchanged = a->count > 1 && b->count > 1 && a->characters[0] == b->characters[1] &&
        a->characters[1] == b->characters[0];
    return a->capital != b->capital && !exchanged;
}
/* `item1` and `item2` are two names and no mistake. */
static bool same_digits(const SpelledName *a, const SpelledName *b) {
    uint32_t i = 0, j = 0;
    for (;; ++i, ++j) {
        while (i < a->count && !(a->characters[i] >= '0' && a->characters[i] <= '9')) ++i;
        while (j < b->count && !(b->characters[j] >= '0' && b->characters[j] <= '9')) ++j;
        if (i == a->count || j == b->count) return i == a->count && j == b->count;
        if (a->characters[i] != b->characters[j]) return false;
    }
}
/* How many mistakes a name of this length can have. With more of them it is as
 * near to names that mean something else. */
static uint32_t spelling_limit(uint32_t length) {
    return length < 3 ? 0 : length < 8 ? 1 : 2;
}
static uint32_t smaller(uint32_t a, uint32_t b) {
    return a < b ? a : b;
}
/* Characters that are missing, too many, other ones, or exchanged with their
 * neighbour. Upper and lower case do not count. Only the last of these leaves
 * a very short word the same: `get` and `set`, or `run` and `rune`, are two. */
static uint32_t spelled_apart(const SpelledName *a, const SpelledName *b) {
    uint32_t rows[3][SPELLING_LENGTH + 1] = {{0}};
    uint32_t *before = rows[0], *above = rows[1], *row = rows[2];
    const uint32_t cost = a->count < 4 ? 2 : 1;
    for (uint32_t j = 0; j <= b->count; ++j) above[j] = j * cost;
    for (uint32_t i = 1; i <= a->count; ++i) {
        row[0] = i * cost;
        for (uint32_t j = 1; j <= b->count; ++j) {
            const bool same = a->characters[i - 1] == b->characters[j - 1];
            row[j] = smaller(smaller(row[j - 1], above[j]) + cost, above[j - 1] + (same ? 0 : cost));
            if (i > 1 && j > 1 && a->characters[i - 1] == b->characters[j - 2] &&
                a->characters[i - 2] == b->characters[j - 1]) row[j] = smaller(row[j], before[j - 2] + 1);
        }
        uint32_t *next = before;
        before = above;
        above = row;
        row = next;
    }
    return above[b->count];
}

XR_FUNC void xr_spelling_try(XrSpelling *spelling, const char *asked, size_t asked_length, const char *name,
    size_t name_length, uint32_t number) {
    XR_DCHECK(spelling && asked && name && number, "a comparison needs two names and a number");
    SpelledName a = {{0}, 0, false}, b = {{0}, 0, false};
    if (number == spelling->nearest || !spelled_name(asked, asked_length, &a) || !spelled_name(name, name_length, &b))
        return;
    const uint32_t limit = spelling_limit(a.count), lengths = a.count > b.count ? a.count - b.count : b.count - a.count;
    if (lengths > limit || other_kind(&a, &b) || !same_digits(&a, &b)) return;
    const uint32_t distance = spelled_apart(&a, &b);
    if (distance > limit || (spelling->nearest && distance > spelling->distance)) return;
    spelling->shared = spelling->nearest && distance == spelling->distance;
    if (spelling->shared) return;
    spelling->nearest = number;
    spelling->distance = distance;
}
