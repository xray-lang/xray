/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_xmalloc.c - Unit tests for memory allocator
 *
 * KEY CONCEPT:
 *   Tests the allocation macros and xr_strdup.
 */

#include "../test_framework.h"
#include "base/xchecks.h"
#include "base/xmalloc.h"

/* ========== Basic Allocation Tests ========== */

TEST(malloc_basic) {
    void *p = xr_malloc(128);
    ASSERT_NOT_NULL(p);
    memset(p, 0xAB, 128);
    xr_free(p);
}

TEST(calloc_zeroed) {
    int *arr = (int *) xr_calloc(10, sizeof(int));
    ASSERT_NOT_NULL(arr);
    for (int i = 0; i < 10; i++) {
        ASSERT_EQ_INT(arr[i], 0);
    }
    xr_free(arr);
}

TEST(realloc_grow) {
    int *arr = (int *) xr_malloc(4 * sizeof(int));
    ASSERT_NOT_NULL(arr);
    arr[0] = 10;
    arr[1] = 20;
    arr[2] = 30;
    arr[3] = 40;

    arr = (int *) xr_realloc(arr, 8 * sizeof(int));
    ASSERT_NOT_NULL(arr);
    ASSERT_EQ_INT(arr[0], 10);
    ASSERT_EQ_INT(arr[3], 40);
    xr_free(arr);
}

TEST(free_null_safe) {
    // xr_free(NULL) should not crash
    xr_free(NULL);
}

/* ========== Convenience Macro Tests ========== */

TEST(strdup_basic) {
    char *s = xr_strdup("hello world");
    ASSERT_NOT_NULL(s);
    ASSERT_STR_EQ(s, "hello world");
    xr_free(s);
}

TEST(strdup_null) {
    char *s = xr_strdup(NULL);
    ASSERT_TRUE(s == NULL);
}

TEST(strdup_empty) {
    char *s = xr_strdup("");
    ASSERT_NOT_NULL(s);
    ASSERT_STR_EQ(s, "");
    xr_free(s);
}

/* ========== Main ========== */

int main(void) {
    xr_test_suppress_dialogs();
    RUN_TEST_SUITE("xmalloc Tests");

    RUN_TEST(malloc_basic);
    RUN_TEST(calloc_zeroed);
    RUN_TEST(realloc_grow);
    RUN_TEST(free_null_safe);
    RUN_TEST(strdup_basic);
    RUN_TEST(strdup_null);
    RUN_TEST(strdup_empty);

    TEST_REPORT();
    return TEST_EXIT();
}
