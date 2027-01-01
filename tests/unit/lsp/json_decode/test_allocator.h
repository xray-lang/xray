/* Copyright (c) 2026 Xinglei Xu. MIT License. */
#ifndef JSON_TEST_ALLOCATOR_H
#define JSON_TEST_ALLOCATOR_H
#include "base/xdefs.h"
#include <stddef.h>
#include <stdbool.h>
typedef struct JsonTestStats {size_t attempts,live,bytes;bool injected;} JsonTestStats;
XR_FUNC void *json_test_malloc(size_t);
XR_FUNC void *json_test_calloc(size_t,size_t);
XR_FUNC void *json_test_realloc(void *,size_t);
XR_FUNC char *json_test_strdup(const char *);
XR_FUNC void json_test_free(void *);
XR_FUNC JsonTestStats json_test_stats(void);
XR_FUNC void json_test_fault(size_t);
#endif
