/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_owner_type.h - What a value of a type owns, and who can see it end
 */
#ifndef XXIR_OWNER_TYPE_H
#define XXIR_OWNER_TYPE_H
#include "../types/xty_pool.h"

typedef enum XrXirOwnerKind {
    XR_XIR_OWNER_NONE,     /* Scalars only: nothing to release. */
    XR_XIR_OWNER_STORAGE,  /* Storage alone. No program can tell when it goes. */
    XR_XIR_OWNER_IDENTITY, /* Reaches something whose end a program can observe. */
    XR_XIR_OWNER_BORROWED  /* A view or a pointer: the owner of its storage must outlive it. */
} XrXirOwnerKind;

/* Work holds three entries for each type of the pool, all zero between calls.
 * A type parameter counts as an identity: its argument can be one. */
XR_FUNC XrXirOwnerKind xr_xir_type_owner_kind(const XrXirTypes *types, XrXirType type, uint32_t *work);

#endif // XXIR_OWNER_TYPE_H
