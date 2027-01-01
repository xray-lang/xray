/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_value_compile_blocks.h - Compile resources whose every block is counted and can be refused
 *
 * KEY CONCEPT:
 *   Type arenas and compile-time values take their memory from compile resources alone.
 */
#ifndef XIR_VALUE_COMPILE_BLOCKS_H
#define XIR_VALUE_COMPILE_BLOCKS_H
#include "base/xmalloc.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
/* Each block starts with its size and its own address while it is live. */
typedef union ValueCompileBlock {
    struct { size_t bytes; const void *self; } data;
    long double alignment;
} ValueCompileBlock;
static size_t value_compile_calls, value_compile_live, value_compile_bytes;
static size_t value_compile_fail_at = SIZE_MAX;
static bool value_compile_injected;
static void *value_compile_malloc(size_t bytes) {
    if (value_compile_calls++ == value_compile_fail_at) { value_compile_injected = true; return NULL; }
    ValueCompileBlock *block = bytes <= SIZE_MAX - sizeof(*block) ? xr_malloc(sizeof(*block) + bytes) : NULL;
    if (!block) return NULL;
    block->data.bytes = bytes; block->data.self = block;
    ++value_compile_live; value_compile_bytes += bytes;
    return block + 1;
}
static void value_compile_free(void *p) {
    if (!p) return;
    ValueCompileBlock *block = (ValueCompileBlock *)p - 1;
    CHECK(block->data.self == block && value_compile_live && block->data.bytes <= value_compile_bytes);
    --value_compile_live; value_compile_bytes -= block->data.bytes;
    block->data.self = NULL;
    xr_free(block);
}
#pragma push_macro("xr_malloc")
#pragma push_macro("xr_free")
#undef xr_malloc
#undef xr_free
#define xr_malloc(bytes) value_compile_malloc(bytes)
#define xr_free(p) value_compile_free(p)
#include "base/xcompile_resources.c"
#pragma pop_macro("xr_free")
#pragma pop_macro("xr_malloc")
#endif // XIR_VALUE_COMPILE_BLOCKS_H
