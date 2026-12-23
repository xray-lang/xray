/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_host_stat.h - Billed filesystem query and immutable class payload
 */
#ifndef XNATIVE_HOST_STAT_H
#define XNATIVE_HOST_STAT_H
#include "xnative_value_image.h"
#include "os/os_file_metadata.h"

typedef struct XrtHostStatQuery {
    XrtBillingOwner *billing;
    XrOsFileMetadataOwner *owner;
    bool (*current)(void *context);
    void *context;
} XrtHostStatQuery;

/* The caller owns the query's actual temporary-handle storage through drain.
 * Its optional cancellation check and context are synchronous borrows. */
XR_FUNC XrOsIoStatus xrt_host_stat_query(const XrtHostStatQuery *, const XrtManagedHeader *path,
    XrOsFileMetadata *output);

#endif // XNATIVE_HOST_STAT_H
