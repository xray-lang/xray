/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhashmap.h - String-keyed hash table for compiler use
 *
 * KEY CONCEPT:
 *   Simple string->void* hash table using open addressing + linear probing.
 *   For compiler tables; the language's Map has a table of its own.
 *
 * KEY LIFETIME CONTRACT:
 *   Keys are NOT copied. The map stores the caller's pointer, so every
 *   key must outlive the map (interned strings, arena-allocated names,
 *   or string literals). Values are opaque pointers, never owned.
 */

#ifndef XHASHMAP_H
#define XHASHMAP_H

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#include "xdefs.h"
#include "xio_policy.h"

typedef struct XrHashMapEntry {
    char *key;
    void *value;
    uint32_t hash;  // Cached hash (avoids recompute on probe/rehash)
} XrHashMapEntry;

typedef struct XrHashMap {
    XrHashMapEntry *entries;
    uint32_t capacity;
    uint32_t count;
} XrHashMap;

/* The mandatory policy is copied into private aligned owner storage. Keys and
 * values remain borrowed. Failed mutations preserve all prior entries; work
 * and cumulative allocations stay consumed. Owned blocks keep a compile ledger
 * alive, while other policy contexts must outlive this map. */
XR_FUNC XrOsIoStatus xr_hashmap_owned_new(const XrOsIoPolicy *policy, XrHashMap **output);
XR_FUNC void xr_hashmap_owned_free(XrHashMap *map);
XR_FUNC XrOsIoStatus xr_hashmap_owned_set(XrHashMap *map, const char *key, void *value);
/* Missing keys publish NULL on OK. Resource failures preserve output. */
XR_FUNC XrOsIoStatus xr_hashmap_owned_get(const XrHashMap *map, const char *key, void **output);

typedef void (*XrHashMapIterFunc)(const char *key, void *value, void *userdata);
/* Cleanup invokes each callback once without fresh work admission, then frees
 * the map. Callbacks may release borrowed keys/values but cannot fail or mutate
 * the map. A NULL callback is equivalent to owned_free. */
XR_FUNC void xr_hashmap_owned_dispose(XrHashMap *map, XrHashMapIterFunc cleanup, void *userdata);
// Get count of active entries
static inline uint32_t xr_hashmap_count(XrHashMap *map) {
    return map ? map->count : 0;
}

#endif  // XHASHMAP_H
