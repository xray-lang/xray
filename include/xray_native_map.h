/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xray_native_map.h - Storage and operations of Map and Set
 *
 * KEY CONCEPT:
 *   Map<string, i64> has rows of its own, which generated code reads inline.
 *   Every other Map or Set is a hash table whose rows its type plan describes.
 */
#ifndef XRAY_NATIVE_MAP_H
#define XRAY_NATIVE_MAP_H
#include "xray_native_string_value.h"
#include "xray_native_place.h"
#include "xray_native_value_image.h"
#include <string.h>

/* VACATE releases the value of a present key and leaves an empty owner there,
 * so that a caller who took the value first is its only owner. The key keeps
 * its place until a SET fills it again. Only a hash table has owners to lose. */
typedef enum XrtMapUpdateKind {
    XRT_MAP_UPDATE_SET, XRT_MAP_UPDATE_REMOVE, XRT_MAP_UPDATE_CLEAR, XRT_MAP_UPDATE_VACATE
} XrtMapUpdateKind;

typedef struct XrtMapUpdate {
    XrtMapUpdateKind operation;
    const XrtStringBacking *key;
    int64_t value;
} XrtMapUpdate;

typedef struct XrtMapInput {
    XrtStringBacking *const *keys;
    const int64_t *values;
    size_t count;
} XrtMapInput;
typedef struct XrtMapBackingRow XrtMapBackingRow;
typedef struct XrtMapBacking XrtMapBacking;
typedef struct XrtMapLiteralOrigin { uint32_t kind, line, column; } XrtMapLiteralOrigin;
typedef struct XrtMapLiteral {
    const char *path;
    size_t path_length;
    const XrtMapLiteralOrigin *items;
    size_t count;
} XrtMapLiteral;
/* Kind zero consumes an explicit key/value; kind one consumes a spread Map.
 * Inputs and provenance remain live and unchanged through the synchronous call. */
typedef union XrtMapLiteralSource {
    const XrtStringBacking *key;
    const XrtMapBacking *spread;
} XrtMapLiteralSource;
typedef struct XrtMapLiteralInput {
    XrtMapLiteralSource source;
    int64_t value;
} XrtMapLiteralInput;
typedef struct XrtMapLiteralDuplicate { size_t first, second; } XrtMapLiteralDuplicate;
/* Any Map or Set. A key is one word: a String pointer, a sign- or
 * zero-extended integer, the bits of a float or the tag of an enum. A value is
 * read from its own typed home, which stays live and unchanged. A Set has no
 * values. */
typedef struct XrtHashLiteralInput {
    union { uint64_t key; const XrtManagedHeader *spread; } source;
    const void *value;
} XrtHashLiteralInput;
typedef struct XrtHashUpdate {
    XrtMapUpdateKind operation;
    uint64_t key;
    const void *value;
} XrtHashUpdate;
#ifndef __cplusplus
/* The value of a Map row follows its row. */
typedef struct XrtHashRow {
    size_t bucket, order, rank, entry_order;
    uint64_t hash;
    union { XrtStringBacking *text; uint64_t bits; } key;
} XrtHashRow;
/* The rows follow the table. */
typedef struct XrtHashBacking {
    XrtManagedHeader managed;
    size_t length, capacity, order_count;
} XrtHashBacking;
struct XrtMapBackingRow {
    XrtStringBacking *key;
    int64_t value;
    uint64_t hash;
    size_t entry_order, bucket, order, rank;
};
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4200) /* C11 flexible array member */
#endif
struct XrtMapBacking {
    XrtManagedHeader managed;
    size_t length, capacity, order_count;
    XrtMapBackingRow rows[];
};
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
_Static_assert(offsetof(XrtMapBacking, length) == 16 && offsetof(XrtMapBacking, capacity) == 24 &&
    offsetof(XrtMapBacking, order_count) == 32 && offsetof(XrtMapBacking, rows) == 40 &&
    sizeof(XrtMapBacking) == 40 && sizeof(XrtMapBackingRow) == 56 && offsetof(XrtMapBackingRow, key) == 0,
    "Map has a fixed prefix and a fixed offset for the owner of each row");
_Static_assert(sizeof(XrtHashBacking) == 40 && sizeof(XrtHashRow) == 48 && _Alignof(XrtHashRow) == 8,
    "a Map or Set has word-aligned rows after a fixed prefix");
#endif
#ifdef __cplusplus
extern "C" {
#endif
/* Receivers consume compiler-admitted live String/Map borrows from the active
 * execution. They do not validate arbitrary headers or grant mutation rights.
 * Constructors return their owner, or NULL after recording a failure on the
 * execution. GET copies a scalar result; INDEX preserves the missing-key typed
 * panic. All borrows survive the call. */
XRAY_API XrtManagedHeader *xrt_native_map_create(const XrtMapInput *, uint32_t source_id);
/* Literal inputs keep explicit provenance through spreads. A duplicate leaves
 * the construction before creating the full owned E0434 message. */
XRAY_API XrtManagedHeader *xrt_native_map_literal_create(
    const XrtMapLiteral *, const XrtMapLiteralInput *, uint32_t source_id);
XRAY_API bool xrt_native_map_get(const XrtManagedHeader *, const XrtStringBacking *,
    int64_t *value, uint32_t source_id);
/* A Map or Set of the type that the image names. A duplicate explicit key
 * panics with both source positions. */
XRAY_API XrtManagedHeader *xrt_native_hash_literal_create(const XrtValueImage *, uint32_t type,
    const XrtMapLiteral *, const XrtHashLiteralInput *, uint32_t source_id);
/* The value in its row, borrowed until the table next changes or retires.
 * FIND answers NULL and INDEX panics when the key is missing. */
XRAY_API const void *xrt_native_hash_find(const XrtManagedHeader *, uint64_t key);
XRAY_API const void *xrt_native_hash_index(const XrtManagedHeader *, uint64_t key, uint32_t source_id);
/* The entry at an insertion position. A String key is borrowed. */
XRAY_API const void *xrt_native_hash_at(const XrtManagedHeader *, int64_t ordinal, uint64_t *key, uint32_t source_id);
static inline uint64_t xrt_hash_key_from_f64(double value) {
    uint64_t key;
    memcpy(&key, &value, sizeof(key));
    return key;
}
static inline uint64_t xrt_hash_key_from_f32(float value) {
    uint32_t key;
    memcpy(&key, &value, sizeof(key));
    return key;
}
static inline double xrt_hash_key_to_f64(uint64_t key) {
    double value;
    memcpy(&value, &key, sizeof(value));
    return value;
}
static inline float xrt_hash_key_to_f32(uint64_t key) {
    float value;
    const uint32_t bits = (uint32_t)key;
    memcpy(&value, &bits, sizeof(value));
    return value;
}
/* The key and the value at an insertion position of an i64 Map. */
XRAY_API XrtManagedHeader *xrt_native_map_key_at(const XrtManagedHeader *, int64_t ordinal, uint32_t source_id);
XRAY_API int64_t xrt_native_map_value_at(const XrtManagedHeader *, int64_t ordinal, uint32_t source_id);
XRAY_API XrtManagedHeader *xrt_native_hash_column(const XrtValueImage *, uint32_t array_type,
    const XrtManagedHeader *, bool keys, uint32_t source_id);
/* Answers whether a key was removed. */
XRAY_API bool xrt_native_hash_update_place(XrtPlace, const XrtValueImage *, uint32_t type,
    const XrtHashUpdate *, uint32_t source_id);
typedef enum XrtMapProjection {
    XRT_MAP_KEYS, XRT_MAP_VALUES, XRT_MAP_DISPLAY,
} XrtMapProjection;
XRAY_API XrtManagedHeader *xrt_native_map_project(
    const XrtManagedHeader *, XrtMapProjection, uint32_t source_id);
XRAY_API int64_t xrt_native_map_index(const XrtManagedHeader *, const XrtStringBacking *, uint32_t source_id);
/* The String's content hash, computed and cached on first use. Zero is a
 * valid hash and is simply recomputed. */
XRAY_API uint64_t xrt_string_hash(const XrtStringBacking *);
#ifndef __cplusplus
/* Keys of equal hash usually match; short keys compare in place instead of
 * calling into the C library. */
static inline bool xrt_map_key_bytes_equal(const XrtStringBacking *left, const XrtStringBacking *right) {
    size_t length = left->length;
    if (length != right->length) return false;
    if (length > 16) return !memcmp(left->bytes, right->bytes, length);
    for (size_t i = 0; i < length; ++i)
        if (left->bytes[i] != right->bytes[i]) return false;
    return true;
}
/* The lookup of an i64-valued Map, inlined into generated code. The rows,
 * buckets and hashes are the same fields the runtime probe reads, so both
 * find the same entry. A verified program passes only live scalar Maps. */
static inline bool xrt_map_lookup_i64(const XrtManagedHeader *owner, const XrtStringBacking *key, int64_t *value) {
    const XrtMapBacking *map = (const XrtMapBacking *)owner;
    uint64_t hash = atomic_load_explicit(&((XrtStringBacking *)key)->cached_hash, memory_order_relaxed);
    if (!hash) hash = xrt_string_hash(key);
    size_t capacity = map->capacity;
    if (!capacity) return false;
    size_t mask = capacity - 1, bucket = (size_t)hash & mask;
    for (size_t remaining = capacity; remaining; --remaining, bucket = (bucket + 1) & mask) {
        size_t index = map->rows[bucket].bucket;
        if (!index) return false;
        const XrtMapBackingRow *entry = &map->rows[index - 1];
        if (entry->hash == hash && (entry->key == key || xrt_map_key_bytes_equal(entry->key, key))) {
            *value = entry->value;
            return true;
        }
    }
    return false;
}
#endif
/* REPLACE checks the actual binding's readiness and existing authority.
 * Failures release the binding before entering nonlocal recovery, and removed
 * changes only after success. */
XRAY_API void xrt_native_map_update_place(XrtPlace,
    const XrtMapUpdate *, bool *removed, uint32_t source_id);
#ifdef __cplusplus
}
#endif
#endif // XRAY_NATIVE_MAP_H
