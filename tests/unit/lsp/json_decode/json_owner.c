/* Copyright (c) 2026 Xinglei Xu. MIT License. */
#include "test_allocator.h"
#include "base/xmalloc.h"
#undef xr_malloc
#undef xr_calloc
#undef xr_realloc
#undef xr_free
#undef xr_strdup
#define xr_malloc json_test_malloc
#define xr_calloc json_test_calloc
#define xr_realloc json_test_realloc
#define xr_free json_test_free
#define xr_strdup json_test_strdup
#include "base/xjson.c"
