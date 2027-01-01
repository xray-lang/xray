/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xarena.h - Shared bump allocator with explicit storage ownership
 */
#ifndef XARENA_H
#define XARENA_H

#include "xarena_backing.h"

#define XR_ARENA_SEGMENT_SIZE (64 * 1024)
#define XR_ARENA_ALIGNMENT 8

typedef struct XrArenaSegment XrArenaSegment;

/* Zero-initialize before first open. An open arena cannot be copied or moved.
 * First failure is sticky until destroy; even failed open must be destroyed.
 * The copied backing retains context until all segments are physically freed. */
typedef struct XrArena {
    XrArenaSegment *head;
    char *position;
    char *limit;
    XrArenaBacking backing;
    XrArenaStatus status;
    bool retained;
} XrArena;

XR_FUNC XrArenaStatus xr_arena_open(XrArena *arena, size_t initial_size, const XrArenaBacking *backing);
XR_FUNC XrArenaStatus xr_arena_status(const XrArena *arena);
XR_FUNC void *xr_arena_alloc(XrArena *arena, size_t size);
XR_FUNC void *xr_arena_alloc_array(XrArena *arena, size_t elem_size, size_t count);
XR_FUNC void xr_arena_destroy(XrArena *arena);
XR_FUNC char *xr_arena_strndup(XrArena *arena, const char *str, size_t len);

#endif // XARENA_H
