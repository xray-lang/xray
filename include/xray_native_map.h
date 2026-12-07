/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xray_native_map.h - Fixed String-key Map storage with typed row owners
 *
 * KEY CONCEPT:
 *   Each row owns its key. Managed values also occupy an owner slot. Empty rows
 *   have null owners. Bucket, order and rank indexes are scalars.
 */
#ifndef XRAY_NATIVE_MAP_H
#define XRAY_NATIVE_MAP_H
#include "xray_native_string_value.h"
#include "xray_native_place.h"
#include "xray_native_value_image.h"
#include <string.h>

typedef enum XrtMapUpdateKind {
    XRT_MAP_UPDATE_SET, XRT_MAP_UPDATE_REMOVE, XRT_MAP_UPDATE_CLEAR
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
typedef struct XrtMapStringLiteralInput {
    XrtMapLiteralSource source;
    XrtStringBacking *value;
} XrtMapStringLiteralInput;
/* The emitting backend snapshots each complete scalar Sum before calling
 * the allocator. Inputs and their opaque key/spread borrows stay live and
 * unchanged until the synchronous construction returns. */
typedef struct XrtMapJsonValueInput {
    XrtMapLiteralSource source;
    uint64_t value[2];
} XrtMapJsonValueInput;
/* Address of an exact typed record in the active receiving Root on direct
 * backend calls. The bytes remain stable throughout the synchronous call. */
typedef struct XrtMapRecordValueInput {
    XrtMapLiteralSource source;
    const void *row;
} XrtMapRecordValueInput;
typedef struct XrtNativeMapJsonUpdate {
    const XrtValueImage *image;
    uint32_t type;
    XrtMapUpdateKind operation;
    const XrtStringBacking *key;
    /* SET borrows 16 canonical scalar bytes aligned as uint64_t. */
    const void *scalar;
} XrtNativeMapJsonUpdate;
typedef struct XrtMapLiteralDuplicate { size_t first, second; } XrtMapLiteralDuplicate;
#ifndef __cplusplus
struct XrtMapBackingRow {
    XrtStringBacking *key;
    union { int64_t value; XrtStringBacking *string_value; XrtManagedHeader *value_owner; };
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
    sizeof(XrtMapBacking) == 40 && sizeof(XrtMapBackingRow) == 56 && offsetof(XrtMapBackingRow, key) == 0 &&
    offsetof(XrtMapBackingRow, string_value) == 8 && offsetof(XrtMapBackingRow, value_owner) == 8,
    "Map has a fixed prefix and fixed offsets for each potential row owner");
#endif
#ifdef __cplusplus
extern "C" {
#endif
/* Receivers consume compiler-admitted live String/Map borrows from the active
 * execution. They do not validate arbitrary headers or grant mutation rights.
 * Constructors receive a true-empty stable slot. GET copies a scalar result;
 * INDEX preserves the missing-key typed panic. All borrows survive the call. */
XRAY_API void xrt_native_map_create(XrtManagedFrame *, size_t slot,
    const XrtMapInput *, uint32_t source_id);
/* Literal inputs keep explicit provenance through spreads. A duplicate leaves
 * the constructor transaction before creating the full owned E0434 message. */
XRAY_API void xrt_native_map_literal_create(XrtManagedFrame *, size_t slot,
    const XrtMapLiteral *, const XrtMapLiteralInput *, uint32_t source_id);
XRAY_API void xrt_native_map_bool_literal_create(XrtManagedFrame *, size_t slot,
    const XrtMapLiteral *, const XrtMapLiteralInput *, uint32_t source_id);
XRAY_API bool xrt_native_map_bool_get(const XrtManagedHeader *, const XrtStringBacking *,
    bool *value, uint32_t source_id);
static inline int64_t xrt_map_f64_literal_bits(double value) {
    int64_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}
XRAY_API void xrt_native_map_f64_literal_create(XrtManagedFrame *, size_t slot,
    const XrtMapLiteral *, const XrtMapLiteralInput *, uint32_t source_id);
XRAY_API bool xrt_native_map_f64_get(const XrtManagedHeader *, const XrtStringBacking *,
    double *value, uint32_t source_id);
XRAY_API void xrt_native_map_string_from_arrays(XrtManagedFrame *, size_t slot,
    const XrtManagedHeader *keys, const XrtManagedHeader *values, uint32_t source_id);
XRAY_API void xrt_native_map_f64_from_arrays(XrtManagedFrame *, size_t slot,
    const XrtManagedHeader *keys, const XrtManagedHeader *values, uint32_t source_id);
XRAY_API void xrt_native_map_bool_from_arrays(XrtManagedFrame *, size_t slot,
    const XrtManagedHeader *keys, const XrtManagedHeader *values, uint32_t source_id);
XRAY_API void xrt_native_map_string_literal_create(XrtManagedFrame *, size_t slot,
    const XrtMapLiteral *, const XrtMapStringLiteralInput *, uint32_t source_id);
XRAY_API void xrt_native_map_json_literal_create(XrtManagedFrame *, size_t slot,
    const XrtValueImage *, uint32_t type, const XrtMapLiteral *, const XrtMapJsonValueInput *, uint32_t source_id);
XRAY_API bool xrt_native_map_json_lookup(const XrtValueImage *, uint32_t type,
    const XrtManagedHeader *, const XrtStringBacking *, void *value, uint32_t source_id);
XRAY_API void xrt_native_map_json_key_at(XrtManagedFrame *, size_t slot, const XrtValueImage *,
    uint32_t type, const XrtManagedHeader *, int64_t ordinal, uint32_t source_id);
XRAY_API void xrt_native_map_json_value_at(const XrtValueImage *, uint32_t type,
    const XrtManagedHeader *, int64_t ordinal, void *value, uint32_t source_id);
XRAY_API void xrt_native_map_record_literal_create(XrtManagedFrame *, size_t slot,
    const XrtValueImage *, uint32_t type, const XrtMapLiteral *, const XrtMapRecordValueInput *, uint32_t source_id);
XRAY_API const void *xrt_native_map_record_index(const XrtValueImage *, uint32_t type,
    const XrtManagedHeader *, const XrtStringBacking *, uint32_t source_id);
XRAY_API void xrt_native_map_record_set(XrtPlace, XrtManagedFrame *, size_t workspace,
    const XrtValueImage *, uint32_t type, const XrtStringBacking *, const void *row, uint32_t source_id);
XRAY_API void xrt_native_map_json_update_place(XrtPlace, XrtManagedFrame *, size_t workspace,
    const XrtNativeMapJsonUpdate *, bool *removed, uint32_t source_id);
XRAY_API void xrt_native_map_json_values(XrtManagedFrame *, size_t slot,
    const XrtValueImage *, uint32_t array_type, const XrtManagedHeader *, uint32_t source_id);
typedef struct XrtNativeMapStringGet {
    XrtManagedFrame *frame;
    size_t destination, temporary, offset, temporary_owner_offset;
    const XrtManagedHeader *map;
    const XrtStringBacking *key;
} XrtNativeMapStringGet;
XRAY_API void xrt_native_map_string_get(const XrtNativeMapStringGet *, uint32_t source_id);
XRAY_API void xrt_native_map_string_index(XrtManagedFrame *, size_t slot,
    const XrtManagedHeader *, const XrtStringBacking *, uint32_t source_id);
XRAY_API bool xrt_native_map_get(const XrtManagedHeader *, const XrtStringBacking *,
    int64_t *value, uint32_t source_id);
typedef enum XrtMapProjection {
    XRT_MAP_KEYS, XRT_MAP_VALUES, XRT_MAP_DISPLAY,
} XrtMapProjection;
XRAY_API void xrt_native_map_project(XrtManagedFrame *, size_t slot,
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
/* REPLACE checks the actual binding's readiness and existing authority. The
 * distinct workspace is true-empty; failures leave the transaction before
 * entering nonlocal recovery, and removed changes only after success. */
XRAY_API void xrt_native_map_update_place(XrtPlace, XrtManagedFrame *, size_t workspace,
    const XrtMapUpdate *, bool *removed, uint32_t source_id);
XRAY_API void xrt_native_map_string_set_local(XrtPlace, XrtManagedFrame *, size_t workspace,
    const XrtStringBacking *key, const XrtStringBacking *value, uint32_t source_id);
XRAY_API void xrt_native_map_bool_set_local(XrtPlace, XrtManagedFrame *, size_t workspace,
    const XrtStringBacking *, bool value, uint32_t source_id);
XRAY_API void xrt_native_map_f64_set_local(XrtPlace, XrtManagedFrame *, size_t workspace,
    const XrtStringBacking *, int64_t bits, uint32_t source_id);
#ifdef __cplusplus
}
#endif
#endif // XRAY_NATIVE_MAP_H
