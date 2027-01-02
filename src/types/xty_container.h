/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xty_container.h - Types whose values have a container in them
 *
 * KEY CONCEPT:
 *   A container is a value, but its elements stand in storage that several
 *   values can share. A type that has one in it needs more than its own bytes
 *   for a copy that shares nothing. An object is not copied with the
 *   references to it, so a class does not pass this on.
 */
#ifndef XTY_CONTAINER_H
#define XTY_CONTAINER_H
#include "xty_pool.h"

/* What the caller knows of a type parameter. */
typedef struct XrXirContainerQuery {
    const XrXirTypes *types;
    /* Whether a type argument with a container can stand for the parameter.
     * Without a callback it can. */
    bool (*open)(void *context, XrXirType parameter);
    void *context;
    /* Whether a generic nominal type may stand for a unique value, even
     * when its type argument does not occur in any field. */
    bool (*once)(void *context, XrXirType type);
} XrXirContainerQuery;

/* Whether values of `type` have a container in them, or could have one. A type
 * that is declared `move` counts, because it has no copies at all. */
XR_FUNC bool xr_xir_type_has_container(const XrXirContainerQuery *query, XrXirType type);

/* Existing values that require an explicit move or copy. */
XR_FUNC bool xr_xir_type_needs_transfer(const XrXirContainerQuery *query, XrXirType type);

/* Whether a read needs its place until the operation finishes. BESIDE_REF
 * asks whether the same call can also lend that place for writing. */
XR_FUNC bool xr_xir_type_read_in_place(const XrXirContainerQuery *query, XrXirType type, bool beside_ref);

#endif // XTY_CONTAINER_H
