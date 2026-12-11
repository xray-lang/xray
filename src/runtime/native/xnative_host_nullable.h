/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_host_nullable.h - Layout of a one-owner Nullable value
 *
 * KEY CONCEPT:
 *   A producer of an optional owned value returns its owner, or NULL for
 *   None. The caller's Nullable home has this layout; present is true
 *   exactly when owner is not NULL.
 */
#ifndef XNATIVE_HOST_NULLABLE_H
#define XNATIVE_HOST_NULLABLE_H
#include "base/xdefs.h"
#include "xnative_managed_root.h"

typedef struct XrtHostNullableOwner {
    uint8_t present;
    XrtManagedHeader *owner;
} XrtHostNullableOwner;

#endif // XNATIVE_HOST_NULLABLE_H
