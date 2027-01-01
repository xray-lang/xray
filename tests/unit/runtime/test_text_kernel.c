/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_text_kernel.c - Independent boundary and fault tests for the shared
 * typed text kernel
 *
 * The kernel is the one implementation of string/rune value semantics that
 * every executor compiles, so its correctness cannot be inferred from two
 * executors agreeing with each other.  These checks use answers written down
 * independently of any executor: UTF-8 forms from RFC 3629, the exact decimal
 * rendering of i64 extremes, and UTF-8 encodings computed by hand.
 */

#include "shared/xr_text_kernel.h"
#include "shared/xr_utf8_core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REQUIRE(condition)                                                                         \
    do {                                                                                           \
        if (!(condition)) {                                                                        \
            fprintf(stderr, "requirement failed at %s:%d: %s\n", __FILE__, __LINE__, #condition);  \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

static int utf8_is_valid(const uint8_t *bytes, size_t size) {
    return xr_utf8_core_scan_strict(bytes, size).error == XR_UTF8_OK;
}

typedef struct Utf8Case {
    const char *label;
    const uint8_t bytes[8];
    size_t size;
    int valid;
} Utf8Case;

static void test_utf8_admission(void) {
    static const Utf8Case cases[] = {
        {"empty", {0}, 0u, 1},
        {"ascii", {'a', 'b', 'c'}, 3u, 1},
        {"embedded nul", {'a', 0x00, 'b'}, 3u, 1},
        {"two-byte minimum U+0080", {0xC2, 0x80}, 2u, 1},
        {"two-byte maximum U+07FF", {0xDF, 0xBF}, 2u, 1},
        {"three-byte minimum U+0800", {0xE0, 0xA0, 0x80}, 3u, 1},
        {"three-byte below surrogates U+D7FF", {0xED, 0x9F, 0xBF}, 3u, 1},
        {"three-byte above surrogates U+E000", {0xEE, 0x80, 0x80}, 3u, 1},
        {"three-byte maximum U+FFFF", {0xEF, 0xBF, 0xBF}, 3u, 1},
        {"four-byte minimum U+10000", {0xF0, 0x90, 0x80, 0x80}, 4u, 1},
        {"four-byte maximum U+10FFFF", {0xF4, 0x8F, 0xBF, 0xBF}, 4u, 1},
        {"mixed", {'x', 0xC3, 0xA9, 0xF0, 0x9F, 0x98, 0x80, 'y'}, 8u, 1},
        {"stray continuation", {0x80}, 1u, 0},
        {"lead 0xC0 overlong", {0xC0, 0x80}, 2u, 0},
        {"lead 0xC1 overlong", {0xC1, 0xBF}, 2u, 0},
        {"three-byte overlong", {0xE0, 0x80, 0x80}, 3u, 0},
        {"four-byte overlong", {0xF0, 0x80, 0x80, 0x80}, 4u, 0},
        {"surrogate U+D800", {0xED, 0xA0, 0x80}, 3u, 0},
        {"surrogate U+DFFF", {0xED, 0xBF, 0xBF}, 3u, 0},
        {"beyond U+10FFFF", {0xF4, 0x90, 0x80, 0x80}, 4u, 0},
        {"lead 0xF5", {0xF5, 0x80, 0x80, 0x80}, 4u, 0},
        {"lead 0xFF", {0xFF}, 1u, 0},
        /* Truncated sequences are followed by a decoy continuation byte past
         * the declared size, so reading one byte too far admits the input
         * instead of being masked by zero padding. */
        {"truncated two-byte", {0xC3, 0xA9}, 1u, 0},
        {"truncated three-byte", {0xE4, 0xB8, 0x96}, 2u, 0},
        {"truncated four-byte", {0xF0, 0x9F, 0x98, 0x80}, 3u, 0},
        {"ascii in continuation slot", {0xE4, 0x41, 0x80}, 3u, 0},
        {"lead byte in continuation slot", {0xC3, 0xC3}, 2u, 0},
        {"0xFF in continuation slot", {0xE4, 0xFF, 0x80}, 3u, 0},
        {"trailing garbage after valid", {'a', 0xC3, 0xA9, 0xBF}, 4u, 0},
    };
    for (size_t index = 0u; index < sizeof(cases) / sizeof(cases[0]); ++index) {
        const Utf8Case *entry = &cases[index];
        int valid = utf8_is_valid(entry->bytes, entry->size);
        if (valid != entry->valid)
            fprintf(stderr, "utf8 case %s: expected %d got %d\n", entry->label, entry->valid,
                    valid);
        REQUIRE(valid == entry->valid);
    }
    REQUIRE(utf8_is_valid(NULL, 0u));
}

static void test_rune_admission_and_encoding(void) {
    static const struct {
        uint32_t rune;
        int scalar;
        size_t size;
        uint8_t encoded[4];
    } cases[] = {
        {0x0u, 1, 1u, {0x00}},
        {0x41u, 1, 1u, {0x41}},
        {0x7Fu, 1, 1u, {0x7F}},
        {0x80u, 1, 2u, {0xC2, 0x80}},
        {0x7FFu, 1, 2u, {0xDF, 0xBF}},
        {0x800u, 1, 3u, {0xE0, 0xA0, 0x80}},
        {0xD7FFu, 1, 3u, {0xED, 0x9F, 0xBF}},
        {0xD800u, 0, 0u, {0}},
        {0xDBFFu, 0, 0u, {0}},
        {0xDC00u, 0, 0u, {0}},
        {0xDFFFu, 0, 0u, {0}},
        {0xE000u, 1, 3u, {0xEE, 0x80, 0x80}},
        {0xFFFFu, 1, 3u, {0xEF, 0xBF, 0xBF}},
        {0x10000u, 1, 4u, {0xF0, 0x90, 0x80, 0x80}},
        {0x1F600u, 1, 4u, {0xF0, 0x9F, 0x98, 0x80}},
        {0x10FFFFu, 1, 4u, {0xF4, 0x8F, 0xBF, 0xBF}},
        {0x110000u, 0, 0u, {0}},
        {0xFFFFFFFFu, 0, 0u, {0}},
    };
    for (size_t index = 0u; index < sizeof(cases) / sizeof(cases[0]); ++index) {
        uint8_t out[XR_TEXT_RUNE_UTF8_MAX] = {0xAA, 0xAA, 0xAA, 0xAA};
        REQUIRE(xr_text_rune_is_scalar(cases[index].rune) == cases[index].scalar);
        REQUIRE(xr_text_encode_rune(cases[index].rune, NULL) == cases[index].size);
        REQUIRE(xr_text_encode_rune(cases[index].rune, out) == cases[index].size);
        REQUIRE(memcmp(out, cases[index].encoded, cases[index].size) == 0);
        /* Every encoding the kernel produces is admitted by the strict validator. */
        if (cases[index].scalar)
            REQUIRE(utf8_is_valid(out, cases[index].size));
    }
}

static void test_i64_display(void) {
    static const struct {
        int64_t value;
        const char *text;
    } cases[] = {
        {0, "0"},
        {7, "7"},
        {-1, "-1"},
        {10, "10"},
        {-10, "-10"},
        {INT64_MAX, "9223372036854775807"},
        {INT64_MIN, "-9223372036854775808"},
        {INT64_MIN + 1, "-9223372036854775807"},
        {1000000000000000000, "1000000000000000000"},
    };
    for (size_t index = 0u; index < sizeof(cases) / sizeof(cases[0]); ++index) {
        uint8_t out[XR_TEXT_I64_DISPLAY_MAX + 1u];
        size_t expected = strlen(cases[index].text);
        memset(out, 0xAA, sizeof(out));
        REQUIRE(xr_text_display_i64(cases[index].value, NULL) == expected);
        REQUIRE(xr_text_display_i64(cases[index].value, out) == expected);
        REQUIRE(memcmp(out, cases[index].text, expected) == 0);
        REQUIRE(out[expected] == 0xAA);
    }
}

static void test_cached_scalar_count(void) {
    static const struct { const char *bytes; size_t size; size_t count; } cases[] = {
        {"", 0u, 0u}, {"abc", 3u, 3u}, {"a\0b", 3u, 3u},
        {"\xC3\xA9", 2u, 1u}, {"\xE4\xB8\x96", 3u, 1u},
        {"\xF0\x9F\x98\x80", 4u, 1u}, {"e\xCC\x81", 3u, 2u},
    };
    REQUIRE(xr_text_scalar_count(NULL, 0u) == 0u);
    for (size_t index = 0u; index < sizeof(cases) / sizeof(cases[0]); ++index) {
        const uint8_t *bytes = (const uint8_t *)cases[index].bytes;
        REQUIRE(utf8_is_valid(bytes, cases[index].size));
        REQUIRE(xr_text_scalar_count(bytes, cases[index].size) == cases[index].count);
    }
}

static void test_u64_display(void) {
    static const struct { uint64_t value; const char *text; } cases[] = {
        {0u, "0"}, {9u, "9"}, {10u, "10"}, {UINT32_MAX, "4294967295"},
        {UINT64_C(9223372036854775808), "9223372036854775808"},
        {UINT64_MAX, "18446744073709551615"},
    };
    for (size_t index = 0u; index < sizeof(cases) / sizeof(cases[0]); ++index) {
        uint8_t out[XR_TEXT_U64_DISPLAY_MAX + 2u];
        size_t expected = strlen(cases[index].text);
        memset(out, 0xAA, sizeof(out));
        REQUIRE(xr_text_display_u64(cases[index].value, NULL) == expected);
        REQUIRE(xr_text_display_u64(cases[index].value, out + 1u) == expected);
        REQUIRE(memcmp(out + 1u, cases[index].text, expected) == 0);
        REQUIRE(out[0] == 0xAA && out[expected + 1u] == 0xAA);
    }
}

static void test_compare(void) {
    static const uint8_t a[] = {'a'};
    static const uint8_t ab[] = {'a', 'b'};
    static const uint8_t abc[] = {'a', 'b', 'c'};
    static const uint8_t b[] = {'b'};
    static const uint8_t e_acute[] = {0xC3, 0xA9};
    static const uint8_t z[] = {'z'};
    static const uint8_t nul_a[] = {0x00, 'a'};
    REQUIRE(xr_text_compare(NULL, 0u, NULL, 0u) == 0);
    REQUIRE(xr_text_compare(NULL, 0u, a, 1u) == -1);
    REQUIRE(xr_text_compare(a, 1u, NULL, 0u) == 1);
    REQUIRE(xr_text_compare(a, 1u, a, 1u) == 0);
    REQUIRE(xr_text_compare(ab, 2u, abc, 3u) == -1);
    REQUIRE(xr_text_compare(abc, 3u, ab, 2u) == 1);
    REQUIRE(xr_text_compare(a, 1u, b, 1u) == -1);
    /* Byte order equals scalar order: U+00E9 sorts after 'z'. */
    REQUIRE(xr_text_compare(e_acute, 2u, z, 1u) == 1);
    /* An embedded NUL is an ordinary byte, not a terminator. */
    REQUIRE(xr_text_compare(nul_a, 2u, a, 1u) == -1);
    REQUIRE(xr_text_compare(nul_a, 2u, nul_a, 2u) == 0);
}

/* Every pair of boundaries is reached from the other in both directions, over
 * texts long enough to mix whole words with single bytes at each alignment. */
static void test_scalar_seek(void) {
    static const uint8_t pattern[] = {
        0x41, 0xc3, 0xa9, 0xe4, 0xb8, 0xad, 0xf0, 0x9f, 0x99, 0x82, 0x00, 0x65, 0xcc, 0x81,
    };
    uint8_t bytes[14 * 7 + 40];
    for (size_t shift = 0; shift < 9; ++shift) {
        size_t size = shift, count = 0, boundaries[sizeof(bytes) + 1];
        memset(bytes, 'a', sizeof(bytes));
        for (size_t repeat = 0; repeat < 7; ++repeat, size += sizeof(pattern)) memcpy(bytes + size, pattern, sizeof(pattern));
        size += 31 - shift;
        for (size_t offset = 0; offset < size; ++offset)
            if ((bytes[offset] & 0xc0) != 0x80) boundaries[count++] = offset;
        boundaries[count] = size;
        for (size_t from = 0; from <= count; ++from)
            for (size_t to = 0; to <= count; ++to)
                REQUIRE((to < from ? xr_text_scalar_backward(bytes, boundaries[from], from - to) :
                    xr_text_scalar_forward(bytes, size, boundaries[from], to - from)) == boundaries[to]);
    }
    REQUIRE(xr_text_scalar_forward(bytes, 0u, 0u, 0u) == 0u && xr_text_scalar_backward(bytes, 0u, 0u) == 0u);
}

static void test_scalar_ranges(void) {
    /* A, e-acute, CJK, supplementary emoji, NUL, e, combining acute. */
    static const uint8_t bytes[] = {
        0x41, 0xc3, 0xa9, 0xe4, 0xb8, 0xad, 0xf0, 0x9f, 0x99, 0x82,
        0x00, 0x65, 0xcc, 0x81,
    };
    static const size_t boundaries[] = {0u, 1u, 3u, 6u, 10u, 11u, 12u, 14u};
    REQUIRE(utf8_is_valid(bytes, sizeof(bytes)));
    for (int64_t start = 0; start <= 7; ++start) {
        for (int64_t end = start; end <= 7; ++end) {
            size_t offset = SIZE_MAX, length = SIZE_MAX;
            REQUIRE(xr_text_scalar_range(bytes, sizeof(bytes), start, end, &offset, &length));
            REQUIRE(offset == boundaries[start]);
            REQUIRE(length == boundaries[end] - boundaries[start]);
        }
    }
    static const int64_t invalid[][2] = {
        {-1, 0}, {0, -1}, {3, 2}, {0, 8}, {8, 8}, {0, INT64_MAX},
        {INT64_MAX, INT64_MAX}, {INT64_MIN, 0},
    };
    for (size_t index = 0u; index < sizeof(invalid) / sizeof(invalid[0]); ++index) {
        size_t offset = SIZE_MAX, length = SIZE_MAX;
        REQUIRE(!xr_text_scalar_range(bytes, sizeof(bytes), invalid[index][0], invalid[index][1],
                                      &offset, &length));
        REQUIRE(offset == 0u && length == 0u);
    }
    size_t offset = SIZE_MAX, length = SIZE_MAX;
    REQUIRE(xr_text_scalar_range(NULL, 0u, 0, 0, &offset, &length));
    REQUIRE(offset == 0u && length == 0u);
    REQUIRE(!xr_text_scalar_range(NULL, 0u, 0, 1, &offset, &length));
    REQUIRE(!xr_text_scalar_range(NULL, 1u, 0, 0, &offset, &length));
    REQUIRE(!xr_text_scalar_range(bytes, sizeof(bytes), 0, 1, NULL, &length));
    REQUIRE(!xr_text_scalar_range(bytes, sizeof(bytes), 0, 1, &offset, NULL));
}

int main(void) {
    test_scalar_seek();
    test_scalar_ranges();
    test_utf8_admission();
    test_rune_admission_and_encoding();
    test_i64_display();
    test_u64_display();
    test_cached_scalar_count();
    test_compare();
    puts("text kernel: PASS");
    return 0;
}
