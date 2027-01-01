/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_string_core.c - Unit tests for runtime-neutral string core helpers
 */

#include "../test_framework.h"
#include "../../../src/shared/xr_string_core.h"

TEST(string_core_index_of_basic_and_long_pattern) {
    const char *s = "hello world";
    ASSERT_EQ_INT(xr_string_core_index_of(s, strlen(s), "hello", 5), 0);
    ASSERT_EQ_INT(xr_string_core_index_of(s, strlen(s), "world", 5), 6);
    ASSERT_EQ_INT(xr_string_core_index_of(s, strlen(s), "o", 1), 4);
    ASSERT_EQ_INT(xr_string_core_index_of(s, strlen(s), "", 0), 0);
    ASSERT_EQ_INT(xr_string_core_index_of(s, strlen(s), "missing", 7), -1);

    const char *long_s = "prefix--longneedle--suffix--longneedle";
    ASSERT_EQ_INT(xr_string_core_index_of(long_s, strlen(long_s), "longneedle", 10), 8);
    ASSERT_EQ_INT(xr_string_core_last_index_of(long_s, strlen(long_s), "longneedle", 10), 28);
}

TEST(string_core_index_of_embedded_nul) {
    const char s[] = {'a', 'b', '\0', 'c', 'd', '\0', 'e'};
    const char needle1[] = {'\0', 'c'};
    const char needle2[] = {'d', '\0', 'e'};
    const char missing[] = {'c', '\0', 'x'};

    ASSERT_EQ_INT(xr_string_core_index_of(s, sizeof(s), needle1, sizeof(needle1)), 2);
    ASSERT_EQ_INT(xr_string_core_index_of(s, sizeof(s), needle2, sizeof(needle2)), 4);
    ASSERT_EQ_INT(xr_string_core_index_of(s, sizeof(s), missing, sizeof(missing)), -1);
    ASSERT_TRUE(xr_string_core_contains(s, sizeof(s), needle2, sizeof(needle2)));
}

TEST(string_core_last_index_of_edges) {
    const char *s = "aaaaa";
    ASSERT_EQ_INT(xr_string_core_last_index_of(s, strlen(s), "aa", 2), 3);
    ASSERT_EQ_INT(xr_string_core_last_index_of(s, strlen(s), "", 0), 5);
    ASSERT_EQ_INT(xr_string_core_last_index_of(s, strlen(s), "aaaaaa", 6), -1);
    ASSERT_EQ_INT(xr_string_core_last_index_of(NULL, 0, "", 0), 0);
}

TEST(string_core_prefix_suffix) {
    const char s[] = {'a', 'b', '\0', 'c', 'd', '\0', 'e'};
    const char prefix[] = {'a', 'b', '\0'};
    const char suffix[] = {'d', '\0', 'e'};

    ASSERT_TRUE(xr_string_core_starts_with(s, sizeof(s), prefix, sizeof(prefix)));
    ASSERT_TRUE(xr_string_core_ends_with(s, sizeof(s), suffix, sizeof(suffix)));
    ASSERT_TRUE(xr_string_core_starts_with(s, sizeof(s), "", 0));
    ASSERT_TRUE(xr_string_core_ends_with(s, sizeof(s), "", 0));
    ASSERT_FALSE(xr_string_core_starts_with(s, sizeof(s), "abx", 3));
    ASSERT_FALSE(xr_string_core_ends_with(s, sizeof(s), "xee", 3));
    ASSERT_FALSE(xr_string_core_starts_with(NULL, 1, "a", 1));
}

TEST(string_core_replace_plan_and_write) {
    char out[32];
    XrStringCoreReplacePlan plan =
        xr_string_core_replace_plan("hello world", 11, "world", 5, "xray", 4, false);
    ASSERT_EQ_INT(plan.kind, XR_STRING_CORE_REPLACE_ALLOC);
    ASSERT_EQ_UINT(plan.len, 10);
    ASSERT_EQ_UINT(plan.count, 1);
    ASSERT_EQ_UINT(
        xr_string_core_replace_write(out, "hello world", 11, "world", 5, "xray", 4, plan, false),
        10);
    ASSERT(strcmp(out, "hello xray") == 0);

    plan = xr_string_core_replace_plan("aaaa", 4, "aa", 2, "X", 1, false);
    ASSERT_EQ_UINT(xr_string_core_replace_write(out, "aaaa", 4, "aa", 2, "X", 1, plan, false), 3);
    ASSERT(strcmp(out, "Xaa") == 0);

    plan = xr_string_core_replace_plan("aaaa", 4, "aa", 2, "X", 1, true);
    ASSERT_EQ_UINT(plan.count, 2);
    ASSERT_EQ_UINT(xr_string_core_replace_write(out, "aaaa", 4, "aa", 2, "X", 1, plan, true), 2);
    ASSERT(strcmp(out, "XX") == 0);

    plan = xr_string_core_replace_plan("abc", 3, "b", 1, "", 0, true);
    ASSERT_EQ_UINT(xr_string_core_replace_write(out, "abc", 3, "b", 1, "", 0, plan, true), 2);
    ASSERT(strcmp(out, "ac") == 0);

    plan = xr_string_core_replace_plan("abc", 3, "", 0, "x", 1, true);
    ASSERT_EQ_INT(plan.kind, XR_STRING_CORE_REPLACE_ORIGINAL);
    plan = xr_string_core_replace_plan("abc", 3, "z", 1, "x", 1, true);
    ASSERT_EQ_INT(plan.kind, XR_STRING_CORE_REPLACE_ORIGINAL);

    const char embedded[] = {'a', '\0', 'b', '\0', 'b'};
    const char needle[] = {'\0', 'b'};
    plan = xr_string_core_replace_plan(embedded, sizeof(embedded), needle, sizeof(needle), "X", 1,
                                       true);
    ASSERT_EQ_INT(plan.kind, XR_STRING_CORE_REPLACE_ALLOC);
    ASSERT_EQ_UINT(plan.len, 3);
    ASSERT_EQ_UINT(plan.count, 2);
    ASSERT_EQ_UINT(xr_string_core_replace_write(out, embedded, sizeof(embedded), needle,
                                                sizeof(needle), "X", 1, plan, true),
                   3);
    ASSERT(memcmp(out, "aXX", 3) == 0);

    ASSERT_EQ_INT(xr_string_core_replace_plan(NULL, 1, "a", 1, "b", 1, false).kind,
                  XR_STRING_CORE_REPLACE_INVALID);
    ASSERT_EQ_INT(xr_string_core_replace_plan("a", 1, NULL, 1, "b", 1, false).kind,
                  XR_STRING_CORE_REPLACE_INVALID);
    ASSERT_EQ_INT(xr_string_core_replace_plan("a", 1, "a", 1, NULL, 1, false).kind,
                  XR_STRING_CORE_REPLACE_INVALID);
}

/* The parse core accepts a whole decimal number and nothing else: surrounding
 * whitespace is allowed, but any residue after the digits rejects the input,
 * so i64.parse("12abc") fails instead of quietly yielding 12. */
TEST(string_parse_int64) {
    XrStringParseIntResult parsed =
        xr_string_parse_int64(" \t\r\n-123 \t", strlen(" \t\r\n-123 \t"));
    ASSERT_EQ_INT(parsed.failure, XR_NUMBER_PARSE_OK);
    ASSERT_EQ_INT(parsed.value, -123);

    parsed = xr_string_parse_int64("+42", 3);
    ASSERT_EQ_INT(parsed.failure, XR_NUMBER_PARSE_OK);
    ASSERT_EQ_INT(parsed.value, 42);

    /* The span, not a NUL, bounds the parse. */
    const char bounded[] = {'1', '2', '3', '4'};
    parsed = xr_string_parse_int64(bounded, 2);
    ASSERT_EQ_INT(parsed.failure, XR_NUMBER_PARSE_OK);
    ASSERT_EQ_INT(parsed.value, 12);

    /* Trailing residue of every shape is a rejection. */
    ASSERT_EQ_INT(xr_string_parse_int64("12abc", 5).failure,
                  XR_NUMBER_PARSE_INVALID_SYNTAX);
    ASSERT_EQ_INT(xr_string_parse_int64("-123tail", 8).failure,
                  XR_NUMBER_PARSE_INVALID_SYNTAX);
    ASSERT_EQ_INT(xr_string_parse_int64("1.5", 3).failure, XR_NUMBER_PARSE_INVALID_SYNTAX);
    ASSERT_EQ_INT(xr_string_parse_int64("12 34", 5).failure, XR_NUMBER_PARSE_INVALID_SYNTAX);
    ASSERT_EQ_INT(xr_string_parse_int64("0x10", 4).failure, XR_NUMBER_PARSE_INVALID_SYNTAX);

    ASSERT_EQ_INT(xr_string_parse_int64("abc", 3).failure, XR_NUMBER_PARSE_INVALID_SYNTAX);
    ASSERT_EQ_INT(xr_string_parse_int64("   ", 3).failure, XR_NUMBER_PARSE_INVALID_SYNTAX);
    ASSERT_EQ_INT(xr_string_parse_int64("", 0).failure, XR_NUMBER_PARSE_INVALID_SYNTAX);
    ASSERT_EQ_INT(xr_string_parse_int64("+", 1).failure, XR_NUMBER_PARSE_INVALID_SYNTAX);
    ASSERT_EQ_INT(xr_string_parse_int64("-", 1).failure, XR_NUMBER_PARSE_INVALID_SYNTAX);
    ASSERT_EQ_INT(xr_string_parse_int64(NULL, 0).failure, XR_NUMBER_PARSE_INVALID_SYNTAX);

    /* Both int64 extremes are representable; one past either end is rejected
     * rather than saturated the way strtoll would. */
    parsed = xr_string_parse_int64("9223372036854775807", 19);
    ASSERT_EQ_INT(parsed.failure, XR_NUMBER_PARSE_OK);
    ASSERT_EQ_INT(parsed.value, INT64_MAX);

    parsed = xr_string_parse_int64("-9223372036854775808", 20);
    ASSERT_EQ_INT(parsed.failure, XR_NUMBER_PARSE_OK);
    ASSERT_EQ_INT(parsed.value, INT64_MIN);

    ASSERT_EQ_INT(xr_string_parse_int64("9223372036854775808", 19).failure,
                  XR_NUMBER_PARSE_OUT_OF_RANGE);
    ASSERT_EQ_INT(xr_string_parse_int64("-9223372036854775809", 20).failure,
                  XR_NUMBER_PARSE_OUT_OF_RANGE);
    ASSERT_EQ_INT(xr_string_parse_int64("99999999999999999999", 20).failure,
                  XR_NUMBER_PARSE_OUT_OF_RANGE);
    ASSERT_EQ_INT(xr_string_parse_int64("99999999999999999999tail", 24).failure,
                  XR_NUMBER_PARSE_INVALID_SYNTAX);
}

/* The bool parser accepts exactly the two case-sensitive words, bounded by
 * the span rather than a NUL, with the same four whitespace characters as the
 * numeric parsers (space, tab, newline, carriage return). */
TEST(string_parse_bool) {
    XrStringParseBoolResult parsed = xr_string_parse_bool("true", 4);
    ASSERT_EQ_INT(parsed.failure, XR_NUMBER_PARSE_OK);
    ASSERT_TRUE(parsed.value);

    parsed = xr_string_parse_bool(" false ", 7);
    ASSERT_EQ_INT(parsed.failure, XR_NUMBER_PARSE_OK);
    ASSERT_FALSE(parsed.value);

    parsed = xr_string_parse_bool(" \t\r\nfalse \t\r\n", strlen(" \t\r\nfalse \t\r\n"));
    ASSERT_EQ_INT(parsed.failure, XR_NUMBER_PARSE_OK);
    ASSERT_FALSE(parsed.value);

    /* A span boundary, not a terminator, decides the word. */
    const char bounded[] = {'t', 'r', 'u', 'e', 'X'};
    parsed = xr_string_parse_bool(bounded, 4);
    ASSERT_EQ_INT(parsed.failure, XR_NUMBER_PARSE_OK);
    ASSERT_TRUE(parsed.value);

    /* The word is case-sensitive and admits no other spelling. */
    ASSERT_EQ_INT(xr_string_parse_bool("TRUE", 4).failure, XR_NUMBER_PARSE_INVALID_SYNTAX);
    ASSERT_EQ_INT(xr_string_parse_bool("True", 4).failure, XR_NUMBER_PARSE_INVALID_SYNTAX);
    ASSERT_EQ_INT(xr_string_parse_bool("tru", 3).failure, XR_NUMBER_PARSE_INVALID_SYNTAX);
    ASSERT_EQ_INT(xr_string_parse_bool("truex", 5).failure, XR_NUMBER_PARSE_INVALID_SYNTAX);
    ASSERT_EQ_INT(xr_string_parse_bool("false ", 6).failure, XR_NUMBER_PARSE_OK);
    ASSERT_EQ_INT(xr_string_parse_bool("1", 1).failure, XR_NUMBER_PARSE_INVALID_SYNTAX);
    ASSERT_EQ_INT(xr_string_parse_bool("0", 1).failure, XR_NUMBER_PARSE_INVALID_SYNTAX);
    ASSERT_EQ_INT(xr_string_parse_bool("", 0).failure, XR_NUMBER_PARSE_INVALID_SYNTAX);
    ASSERT_EQ_INT(xr_string_parse_bool("   ", 3).failure, XR_NUMBER_PARSE_INVALID_SYNTAX);
    ASSERT_EQ_INT(xr_string_parse_bool(NULL, 0).failure, XR_NUMBER_PARSE_INVALID_SYNTAX);

    /* Vertical tab and form feed are not part of the accepted whitespace, and
     * an embedded NUL inside the span is residue rather than a terminator. */
    ASSERT_EQ_INT(xr_string_parse_bool("\vtrue", 5).failure, XR_NUMBER_PARSE_INVALID_SYNTAX);
    ASSERT_EQ_INT(xr_string_parse_bool("\ftrue", 5).failure, XR_NUMBER_PARSE_INVALID_SYNTAX);
    const char embedded[] = {'t', 'r', 'u', 'e', '\0'};
    ASSERT_EQ_INT(xr_string_parse_bool(embedded, 5).failure, XR_NUMBER_PARSE_INVALID_SYNTAX);
}

TEST(string_parse_float64) {
    XrStringParseFloatResult parsed = xr_string_parse_float64(" \n-3.5e2 ", strlen(" \n-3.5e2 "));
    ASSERT_EQ_INT(parsed.failure, XR_NUMBER_PARSE_OK);
    ASSERT_FLOAT_EQ(parsed.value, -350.0, 0.000001);

    parsed = xr_string_parse_float64("+0.25", 5);
    ASSERT_EQ_INT(parsed.failure, XR_NUMBER_PARSE_OK);
    ASSERT_FLOAT_EQ(parsed.value, 0.25, 0.000001);

    const char bounded[] = {'1', '.', '2', '5', '9'};
    parsed = xr_string_parse_float64(bounded, 4);
    ASSERT_EQ_INT(parsed.failure, XR_NUMBER_PARSE_OK);
    ASSERT_FLOAT_EQ(parsed.value, 1.25, 0.000001);

    /* Exact f64 parsing accepts these whole-input decimal forms. */
    parsed = xr_string_parse_float64(".5", 2);
    ASSERT_EQ_INT(parsed.failure, XR_NUMBER_PARSE_OK);
    ASSERT_FLOAT_EQ(parsed.value, 0.5, 0.000001);

    parsed = xr_string_parse_float64("1.", 2);
    ASSERT_EQ_INT(parsed.failure, XR_NUMBER_PARSE_OK);
    ASSERT_FLOAT_EQ(parsed.value, 1.0, 0.000001);

    parsed = xr_string_parse_float64("0.001", 5);
    ASSERT_EQ_INT(parsed.failure, XR_NUMBER_PARSE_OK);
    ASSERT_FLOAT_EQ(parsed.value, 0.001, 0.0000001);

    /* Exactly representable inputs must come back bit-exact, not merely close:
     * this is the fast path that keeps the result correctly rounded. */
    parsed = xr_string_parse_float64("1.5e3", 5);
    ASSERT_EQ_INT(parsed.failure, XR_NUMBER_PARSE_OK);
    ASSERT_TRUE(parsed.value == 1500.0);

    parsed = xr_string_parse_float64("-0", 2);
    ASSERT_EQ_INT(parsed.failure, XR_NUMBER_PARSE_OK);
    ASSERT_TRUE(parsed.value == 0.0);

    ASSERT_EQ_INT(xr_string_parse_float64("1.5x", 4).failure,
                  XR_NUMBER_PARSE_INVALID_SYNTAX);
    ASSERT_EQ_INT(xr_string_parse_float64("-3.5e2tail", 10).failure,
                  XR_NUMBER_PARSE_INVALID_SYNTAX);
    ASSERT_EQ_INT(xr_string_parse_float64("1e", 2).failure, XR_NUMBER_PARSE_INVALID_SYNTAX);
    ASSERT_EQ_INT(xr_string_parse_float64("1e+", 3).failure, XR_NUMBER_PARSE_INVALID_SYNTAX);
    ASSERT_EQ_INT(xr_string_parse_float64(".", 1).failure, XR_NUMBER_PARSE_INVALID_SYNTAX);
    ASSERT_EQ_INT(xr_string_parse_float64("nope", 4).failure, XR_NUMBER_PARSE_INVALID_SYNTAX);
    /* Spellings a libc strtod would accept but the language grammar does not. */
    ASSERT_EQ_INT(xr_string_parse_float64("inf", 3).failure, XR_NUMBER_PARSE_INVALID_SYNTAX);
    ASSERT_EQ_INT(xr_string_parse_float64("nan", 3).failure, XR_NUMBER_PARSE_INVALID_SYNTAX);
    ASSERT_EQ_INT(xr_string_parse_float64("0x1p3", 5).failure,
                  XR_NUMBER_PARSE_INVALID_SYNTAX);

    parsed = xr_string_parse_float64("1e400", 5);
    ASSERT_EQ_INT(parsed.failure, XR_NUMBER_PARSE_OK);
    ASSERT_TRUE(parsed.value == (double) INFINITY);

    ASSERT_EQ_INT(xr_string_parse_float64("\t", 1).failure, XR_NUMBER_PARSE_INVALID_SYNTAX);
    ASSERT_EQ_INT(xr_string_parse_float64("", 0).failure, XR_NUMBER_PARSE_INVALID_SYNTAX);
    ASSERT_EQ_INT(xr_string_parse_float64(NULL, 0).failure, XR_NUMBER_PARSE_INVALID_SYNTAX);
}

TEST_MAIN_BEGIN()

RUN_TEST_SUITE("String Core");
RUN_TEST(string_core_index_of_basic_and_long_pattern);
RUN_TEST(string_core_index_of_embedded_nul);
RUN_TEST(string_core_last_index_of_edges);
RUN_TEST(string_core_prefix_suffix);
RUN_TEST(string_core_replace_plan_and_write);
RUN_TEST(string_parse_int64);
RUN_TEST(string_parse_bool);
RUN_TEST(string_parse_float64);

TEST_MAIN_END()
