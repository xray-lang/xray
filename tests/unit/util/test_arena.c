/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_arena.c - Unit tests for arena memory allocator
 */

#include "../test_framework.h"
#include "base/xarena.h"
#include <stdlib.h>
#include <string.h>

/* What the arena took from its backing and has not given back. */
typedef struct Blocks {
    size_t live, taken, owners;
} Blocks;

static XrArenaStatus blocks_alloc(void *context, size_t bytes, void **output) {
    Blocks *blocks = context;
    void *memory = malloc(bytes);
    if (!memory) return XR_ARENA_OUT_OF_MEMORY;
    ++blocks->live;
    ++blocks->taken;
    *output = memory;
    return XR_ARENA_OK;
}

static void blocks_free(void *context, void *memory) {
    Blocks *blocks = context;
    --blocks->live;
    free(memory);
}

static XrArenaStatus blocks_retain(void *context) {
    ++((Blocks *) context)->owners;
    return XR_ARENA_OK;
}

static void blocks_release(void *context) {
    --((Blocks *) context)->owners;
}

static void open_arena(XrArena *arena, Blocks *blocks, size_t initial) {
    const XrArenaBacking backing = {blocks, blocks_alloc, blocks_free, blocks_retain, blocks_release};
    *arena = (XrArena) {0};
    *blocks = (Blocks) {0};
    ASSERT_EQ_INT(xr_arena_open(arena, initial, &backing), XR_ARENA_OK);
    ASSERT_EQ_UINT(blocks->owners, 1);
    ASSERT_EQ_UINT(blocks->live, 1);
}

static void close_arena(XrArena *arena, const Blocks *blocks) {
    xr_arena_destroy(arena);
    ASSERT_NULL(arena->head);
    ASSERT_EQ_UINT(blocks->live, 0);
    ASSERT_EQ_UINT(blocks->owners, 0);
}

TEST(arena_rows_are_zero_and_apart) {
    XrArena arena;
    Blocks blocks;
    open_arena(&arena, &blocks, 1024);
    int *first = xr_arena_alloc(&arena, sizeof(int)), *second = xr_arena_alloc(&arena, sizeof(int));
    ASSERT_NOT_NULL(first);
    ASSERT_NOT_NULL(second);
    ASSERT_TRUE(first != second);
    ASSERT_EQ_INT(*first, 0);
    *first = 1;
    ASSERT_EQ_INT(*second, 0);

    typedef struct Point {
        int x, y;
        double z;
    } Point;
    Point *point = xr_arena_alloc(&arena, sizeof(Point));
    ASSERT_NOT_NULL(point);
    point->z = 30.5;
    ASSERT_EQ_INT(point->x, 0);
    int *row = xr_arena_alloc_array(&arena, sizeof(int), 100);
    ASSERT_NOT_NULL(row);
    for (int i = 0; i < 100; i++) {
        ASSERT_EQ_INT(row[i], 0);
        row[i] = i * 2;
    }
    ASSERT_EQ_INT(*first, 1);
    ASSERT_FLOAT_EQ(point->z, 30.5, 1e-10);
    close_arena(&arena, &blocks);
}

TEST(arena_copies_a_counted_text) {
    XrArena arena;
    Blocks blocks;
    open_arena(&arena, &blocks, 1024);
    const char *original = "Hello, World!";
    char *copy = xr_arena_strndup(&arena, original, 5);
    ASSERT_NOT_NULL(copy);
    ASSERT_STR_EQ(copy, "Hello");
    char *empty = xr_arena_strndup(&arena, original, 0);
    ASSERT_NOT_NULL(empty);
    ASSERT_STR_EQ(empty, "");
    close_arena(&arena, &blocks);
}

TEST(arena_keeps_rows_while_it_grows) {
    enum { ROWS = 10000 };
    XrArena arena;
    Blocks blocks;
    open_arena(&arena, &blocks, 64);
    int **rows = malloc(ROWS * sizeof(*rows));
    ASSERT_NOT_NULL(rows);
    for (int i = 0; i < ROWS; i++) {
        rows[i] = xr_arena_alloc(&arena, (size_t) (i % 100) + sizeof(int));
        ASSERT_NOT_NULL(rows[i]);
        ASSERT_EQ_UINT((uintptr_t) rows[i] % XR_ARENA_ALIGNMENT, 0);
        *rows[i] = i;
    }
    for (int i = 0; i < ROWS; i++)
        ASSERT_EQ_INT(*rows[i], i);
    free(rows);
    ASSERT_TRUE(blocks.taken > 2);
    close_arena(&arena, &blocks);
}

TEST(arena_takes_a_row_larger_than_a_segment) {
    XrArena arena;
    Blocks blocks;
    open_arena(&arena, &blocks, 1024);
    const size_t size = XR_ARENA_SEGMENT_SIZE * 2;
    char *large = xr_arena_alloc(&arena, size);
    ASSERT_NOT_NULL(large);
    memset(large, 'A', size);
    ASSERT_EQ_INT(large[size - 1], 'A');
    ASSERT_EQ_UINT(blocks.taken, 2);
    close_arena(&arena, &blocks);
}

/* A refusal stays: what follows it would describe a tree with a hole. */
TEST(arena_refuses_sizes_that_wrap) {
    for (int shape = 0; shape < 3; shape++) {
        XrArena arena;
        Blocks blocks;
        open_arena(&arena, &blocks, 1024);
        const char text = 'x';
        void *refused = shape == 0 ? xr_arena_alloc(&arena, SIZE_MAX) :
            shape == 1 ? xr_arena_alloc_array(&arena, 16, SIZE_MAX / 16 + 1) :
            (void *) xr_arena_strndup(&arena, &text, SIZE_MAX);
        ASSERT_NULL(refused);
        ASSERT_EQ_INT(xr_arena_status(&arena), XR_ARENA_OVERFLOW);
        ASSERT_NULL(xr_arena_alloc(&arena, 1));
        ASSERT_EQ_UINT(blocks.taken, 1);
        close_arena(&arena, &blocks);
    }
}

TEST_MAIN_BEGIN()
RUN_TEST_SUITE("Arena");
RUN_TEST(arena_rows_are_zero_and_apart);
RUN_TEST(arena_copies_a_counted_text);
RUN_TEST(arena_keeps_rows_while_it_grows);
RUN_TEST(arena_takes_a_row_larger_than_a_segment);
RUN_TEST(arena_refuses_sizes_that_wrap);
TEST_MAIN_END()
