/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * hirdump_checked.c - Digests of the checked code of a program
 *
 * KEY CONCEPT:
 *   The digest of a packet says that two compilers disagree about a program but
 *   not where. This file runs the packet's own field traversal over single
 *   functions. It includes that traversal instead of repeating the format.
 */
#include "hirdump_checked.h"
#include "types/xcompile_memory.h"
#include "types/xty_interface.h"
#include "types/xty_nominal.h"
#include "types/xty_pool.h"
#include "xir/xxir_implementation.h"
#include "xir/xxir_internal.h"
#include "xir/xxir_checked_codec.inc.c"
#include <stdio.h>

typedef struct FunctionBuffer {
    uint8_t *bytes;
    size_t capacity;
} FunctionBuffer;

static void print_digest(const char *kind, const uint8_t *bytes, size_t size, const char *name, size_t length) {
    uint8_t digest[32];
    xr_sha256(bytes, size, digest);
    printf("%s ", kind);
    for (size_t i = 0; i < sizeof(digest); ++i)
        printf("%02x", digest[i]);
    printf(" %zu %.*s\n", size, (int)length, name);
}

/* Without an output the traversal only measures. */
static XrXirStatus walk_function(const XrXirArtifact *checked, const XrXirFunction *function, uint8_t *output,
    size_t capacity, size_t *size) {
    XrXirCompileContext context = checked->context;
    CheckedCursor c = {.output = output, .capacity = capacity, .structural = context.limits, .remaining = context,
        .status = XR_XIR_OK, .target = checked->target};
    XrXirFunction walked = *function;
    checked_function(&c, &walked);
    *size = c.position;
    return c.status;
}

static XrXirStatus dump_function(const XrXirArtifact *checked, const XrXirFunction *function, FunctionBuffer *buffer) {
    size_t size = 0, written = 0;
    XrXirStatus status = walk_function(checked, function, NULL, SIZE_MAX, &size);
    if (status == XR_XIR_OK && size > buffer->capacity) {
        xr_compile_resources_free(buffer->bytes);
        buffer->capacity = 0;
        buffer->bytes = xir_compile_alloc(&checked->context, size, &status);
        if (buffer->bytes)
            buffer->capacity = size;
    }
    if (status == XR_XIR_OK)
        status = walk_function(checked, function, buffer->bytes, size, &written);
    if (status == XR_XIR_OK && written != size)
        status = XR_XIR_BAD_STRUCTURE;
    if (status == XR_XIR_OK)
        print_digest("function", buffer->bytes, size, function->name ? function->name : "", function->name_length);
    return status;
}

XrXirStatus dump_checked(const XrXirArtifact *checked, const char *path, bool functions) {
    XrXirCheckedPacket packet = {0};
    XrXirStatus status = checked_encode(checked, &packet, NULL, NULL);
    if (status != XR_XIR_OK)
        return status;
    print_digest("packet", packet.bytes, packet.length, path, strlen(path));
    xr_compile_resources_free(packet.bytes);
    FunctionBuffer buffer = {0};
    for (uint32_t i = 0; functions && status == XR_XIR_OK && i < checked->module.function_count; ++i)
        status = dump_function(checked, &checked->module.functions[i], &buffer);
    xr_compile_resources_free(buffer.bytes);
    return status;
}
