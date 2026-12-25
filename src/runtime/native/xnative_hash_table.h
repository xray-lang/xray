/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_hash_table.h - The table behind every Map and Set
 *
 * KEY CONCEPT:
 *   A row holds its key and, in a Map, its value inline. The table keeps the
 *   plan of its Map or Set type, which says how a row is laid out and what it
 *   owns. Keys travel as one word: a String pointer, the bits of a number or
 *   the tag of an enum.
 */
#ifndef XNATIVE_HASH_TABLE_H
#define XNATIVE_HASH_TABLE_H
#include "xnative_backing_types.h"
#include "xnative_place.h"
#include "xnative_value_plan.h"

#include "xray_native_map.h"

/* The Ops of one Map or Set type. They hold the plan of the type. */
XR_FUNC XrtManagedStatus xrt_hash_ops_bind(XrtBillingOwner *, const XrtValuePlan *type, XrtManagedOps **empty);
/* The plan of the Map or Set type, or NULL when the object is neither. */
XR_FUNC const XrtValuePlan *xrt_hash_type(const XrtManagedHeader *);
XR_FUNC const XrtValuePlan *xrt_hash_ops_type(const XrtManagedOps *);
/* Whether both plans describe one Map or Set type. Two images have plans of
 * their own for a String or a number, and those match by kind. Any other key
 * or value is the type of one image and matches by its plan alone. */
XR_FUNC bool xrt_hash_types_match(const XrtValuePlan *, const XrtValuePlan *);
XR_FUNC bool xrt_hash_matches(const XrtManagedHeader *, const XrtValuePlan *type);

/* The key word of a value stored as the plan lays it out, and its bytes. */
XR_FUNC uint64_t xrt_hash_key_load(const XrtValuePlan *key, const void *bytes);
XR_FUNC void xrt_hash_key_store(const XrtValuePlan *key, uint64_t word, void *bytes);

/* The value stored under the key, borrowed from its row, or NULL when the key
 * is missing. A Set answers with a pointer that only says the key is present. */
XR_FUNC const void *xrt_hash_find(const XrtManagedHeader *, uint64_t key);
/* The entry at one insertion position below the length. */
XR_FUNC const void *xrt_hash_at(const XrtManagedHeader *, size_t ordinal, uint64_t *key);
/* Where the table keeps the key of that entry. */
XR_FUNC const void *xrt_hash_key_at(const XrtManagedHeader *, size_t ordinal);

/* Inputs stay live and unchanged through a construction, and every owner in
 * them is held across the allocation. DUPLICATE_KEY names the two explicit
 * items; a spread only overwrites. A Set has no values. */
XR_FUNC XrtManagedStatus xrt_hash_literal_create(XrtManagedOps *, const XrtMapLiteral *,
    const XrtHashLiteralInput *, XrtMapLiteralDuplicate *, XrtManagedHeader **empty);
/* The keys or the values as an Array. Its Ops are those of the scalar family
 * that the kind names, or of an inline Array of the column's plan. */
typedef struct XrtHashColumn {
    bool keys;
    XrtBackingArrayKind kind; /* XRT_BACKING_ARRAY_COUNT selects the inline Ops. */
    const XrtBackingTypes *types;
    XrtManagedOps *inline_ops;
} XrtHashColumn;
XR_FUNC XrtManagedStatus xrt_hash_column_create(const XrtManagedHeader *, const XrtHashColumn *,
    XrtManagedHeader **empty);

/* A unique table with room is edited in place. Otherwise a copy replaces it,
 * and only then does the resolver produce the borrowed Ops of the type. The
 * key and the value stay live and outside the table through the call. */
typedef struct XrtHashResolver {
    XrtManagedStatus (*resolve)(void *context, XrtManagedOps **borrowed);
    void *context;
} XrtHashResolver;
/* Builds a literal. A failure or a duplicate explicit key is recorded on the
 * current execution, and the answer is NULL. */
XR_FUNC XrtManagedHeader *xrt_hash_literal_publish(const XrtMapLiteral *, const XrtHashLiteralInput *,
    const XrtHashResolver *, uint32_t source);
/* The same entries and room in another table of the source's own type. */
XR_FUNC XrtManagedStatus xrt_hash_copy_create(const XrtManagedHeader *, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_hash_update_place(XrtPlace, const XrtHashUpdate *, const XrtHashResolver *,
    bool *removed);
#endif // XNATIVE_HASH_TABLE_H
