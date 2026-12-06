/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_json_host.h - Private host transfer for a static generated JSON root
 */
#ifndef XNATIVE_JSON_HOST_H
#define XNATIVE_JSON_HOST_H

#include "xnative_execution.h"
#include "xnative_value_image.h"

typedef struct XrtNativeJsonHostValue XrtNativeJsonHostValue;
typedef struct XrtNativeJsonHostLanding {
    XrtManagedFrame *frame;
    void *destination, *temporary;
} XrtNativeJsonHostLanding;
typedef void (*XrtNativeJsonHostProduce)(const XrtNativeJsonHostLanding *);

/* Generated entry points bind their own static and immutable image. The
 * translation unit remains loaded through the result's last owner. */
XR_FUNC XrtExecutionStatus xrt_native_json_host_take(const XrtSourceMap *, const XrtValueImage *,
    uint32_t type, XrtNativeJsonHostProduce, XrtValueRoot *, XrtExecutionFailure *,
    XrtNativeJsonHostValue **empty);
XR_FUNC bool xrt_native_json_host_matches(const XrtNativeJsonHostValue *, const XrtValueImage *, uint32_t);
XR_FUNC void xrt_native_json_host_drop(XrtNativeJsonHostValue **owned);

#endif // XNATIVE_JSON_HOST_H
