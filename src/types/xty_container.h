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
} XrXirContainerQuery;

/* Whether values of `type` have a container in them, or could have one. A type
 * that is declared `move` counts, because it has no copies at all. */
XR_FUNC bool xr_xir_type_has_container(const XrXirContainerQuery *query, XrXirType type);

#endif // XTY_CONTAINER_H
