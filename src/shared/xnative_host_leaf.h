/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_host_leaf.h - Admission for the numbered synchronous host ABI
 */
#ifndef XNATIVE_HOST_LEAF_H
#define XNATIVE_HOST_LEAF_H
#include "xnative_declaration.h"
#include <string.h>

typedef enum XrNativeHostShape {
    XR_NATIVE_HOST_NONE,
    XR_NATIVE_HOST_FILE_OPEN_WRITE, XR_NATIVE_HOST_FILE_CLOSE,
    XR_NATIVE_HOST_FILE_STANDARD, XR_NATIVE_HOST_FILE_FLUSH,
    XR_NATIVE_HOST_FILE_WRITE_BYTES, XR_NATIVE_HOST_FILE_WRITE_STRING,
    XR_NATIVE_HOST_FILE_OPEN_READ, XR_NATIVE_HOST_FILE_READ,
    XR_NATIVE_HOST_PIPE_READ, XR_NATIVE_HOST_PIPE_WRITE
} XrNativeHostShape;

static inline XrNativeHostShape xr_native_host_shape(uint32_t callable) {
    switch (callable) {
    case XR_NATIVE_CALLABLE_OS_PIPE_READ: return XR_NATIVE_HOST_PIPE_READ;
    case XR_NATIVE_CALLABLE_OS_PIPE_WRITE: return XR_NATIVE_HOST_PIPE_WRITE;
#define XR_NATIVE_BLOCKING_FILE_OPEN_READ(id) case id: return XR_NATIVE_HOST_FILE_OPEN_READ;
#define XR_NATIVE_BLOCKING_FILE_OPEN_WRITE(id) case id: return XR_NATIVE_HOST_FILE_OPEN_WRITE;
#define XR_NATIVE_BLOCKING_FILE_CLOSE(id) case id: return XR_NATIVE_HOST_FILE_CLOSE;
#define XR_NATIVE_BLOCKING_FILE_FLUSH(id) case id: return XR_NATIVE_HOST_FILE_FLUSH;
#define XR_NATIVE_FILE_STANDARD(id) case id: return XR_NATIVE_HOST_FILE_STANDARD;
#define XR_NATIVE_BLOCKING_FILE_READ(id) case id: return XR_NATIVE_HOST_FILE_READ;
#define XR_NATIVE_BLOCKING_FILE_WRITE(id, kind) case id: return XR_NATIVE_HOST_FILE_WRITE_##kind;
#include "xnative_host_leaves.inc.h"
#undef XR_NATIVE_BLOCKING_FILE_WRITE
#undef XR_NATIVE_BLOCKING_FILE_READ
#undef XR_NATIVE_BLOCKING_FILE_CLOSE
#undef XR_NATIVE_BLOCKING_FILE_FLUSH
#undef XR_NATIVE_FILE_STANDARD
#undef XR_NATIVE_BLOCKING_FILE_OPEN_WRITE
#undef XR_NATIVE_BLOCKING_FILE_OPEN_READ
    default: return XR_NATIVE_HOST_NONE;
    }
}

#endif // XNATIVE_HOST_LEAF_H
