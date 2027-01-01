/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xarena.c - One segment algorithm for explicitly owned storage domains
 */
#include "xarena.h"
#include <string.h>

struct XrArenaSegment {
    struct XrArenaSegment *next;
};

_Static_assert(sizeof(XrArenaSegment) % XR_ARENA_ALIGNMENT == 0,
    "Segment data must preserve arena alignment");

static char *arena_segment_data(XrArenaSegment *segment) {
    return (char *) (segment + 1);
}

static XrArenaStatus arena_fail(XrArena *arena, XrArenaStatus status) {
    if (!arena) return XR_ARENA_BAD_ARGUMENT;
    if (arena->status == XR_ARENA_OK) arena->status = status;
    return arena->status;
}

static bool arena_ready(XrArena *arena) {
    if (!arena || arena->status != XR_ARENA_OK) return false;
    if (!arena->retained || !arena->head) {
        arena_fail(arena, XR_ARENA_BAD_ARGUMENT);
        return false;
    }
    return true;
}

static bool arena_align(XrArena *arena, size_t size, size_t *aligned) {
    if (size > SIZE_MAX - (XR_ARENA_ALIGNMENT - 1)) {
        arena_fail(arena, XR_ARENA_OVERFLOW);
        return false;
    }
    *aligned = (size + XR_ARENA_ALIGNMENT - 1) & ~((size_t) XR_ARENA_ALIGNMENT - 1);
    return true;
}

static XrArenaSegment *arena_segment(XrArena *arena, size_t capacity) {
    if (capacity > SIZE_MAX - sizeof(XrArenaSegment)) {
        arena_fail(arena, XR_ARENA_OVERFLOW);
        return NULL;
    }
    void *memory = NULL;
    XrArenaStatus status = arena->backing.alloc(arena->backing.context,
        sizeof(XrArenaSegment) + capacity, &memory);
    if (arena_fail(arena, status) != XR_ARENA_OK) return NULL;
    XrArenaSegment *segment = memory;
    segment->next = arena->head;
    arena->head = segment;
    arena->position = arena_segment_data(segment);
    arena->limit = arena->position + capacity;
    return segment;
}

XR_FUNC XrArenaStatus xr_arena_open(XrArena *arena, size_t initial_size, const XrArenaBacking *backing) {
    if (!arena) return XR_ARENA_BAD_ARGUMENT;
    if (arena->status != XR_ARENA_OK) return arena->status;
    if (arena->retained || !backing || !backing->alloc || !backing->free ||
        !backing->retain || !backing->release)
        return arena_fail(arena, XR_ARENA_BAD_ARGUMENT);
    arena->backing = *backing;
    XrArenaStatus status = arena->backing.retain(arena->backing.context);
    if (arena_fail(arena, status) != XR_ARENA_OK) return arena->status;
    arena->retained = true;
    if (!initial_size) initial_size = XR_ARENA_SEGMENT_SIZE;
    if (arena_align(arena, initial_size, &initial_size)) arena_segment(arena, initial_size);
    return arena->status;
}

XR_FUNC XrArenaStatus xr_arena_status(const XrArena *arena) {
    return arena ? arena->status : XR_ARENA_BAD_ARGUMENT;
}

static void *arena_bump(XrArena *arena, size_t size) {
    if (!arena_ready(arena)) return NULL;
    if (!size) {
        arena_fail(arena, XR_ARENA_BAD_ARGUMENT);
        return NULL;
    }
    if (!arena_align(arena, size, &size)) return NULL;
    if (size > (size_t) (arena->limit - arena->position)) {
        size_t capacity = size > XR_ARENA_SEGMENT_SIZE ? size : XR_ARENA_SEGMENT_SIZE;
        if (!arena_segment(arena, capacity)) return NULL;
    }
    void *memory = arena->position;
    arena->position += size;
    return memory;
}

XR_FUNC void *xr_arena_alloc(XrArena *arena, size_t size) {
    void *memory = arena_bump(arena, size);
    if (!memory) return NULL;
    memset(memory, 0, size);
    return memory;
}

XR_FUNC void *xr_arena_alloc_array(XrArena *arena, size_t elem_size, size_t count) {
    if (!arena_ready(arena)) return NULL;
    if (!elem_size || !count) {
        arena_fail(arena, XR_ARENA_BAD_ARGUMENT);
        return NULL;
    }
    if (count > SIZE_MAX / elem_size) {
        arena_fail(arena, XR_ARENA_OVERFLOW);
        return NULL;
    }
    return xr_arena_alloc(arena, elem_size * count);
}

XR_FUNC void xr_arena_destroy(XrArena *arena) {
    if (!arena) return;
    while (arena->head) {
        XrArenaSegment *segment = arena->head;
        arena->head = segment->next;
        arena->backing.free(arena->backing.context, segment);
    }
    XrArenaBacking backing = arena->backing;
    bool retained = arena->retained;
    *arena = (XrArena) {0};
    /* The context may contain the arena itself; do not touch it after release. */
    if (retained) backing.release(backing.context);
}

XR_FUNC char *xr_arena_strndup(XrArena *arena, const char *str, size_t len) {
    if (!arena_ready(arena)) return NULL;
    if (!str) {
        arena_fail(arena, XR_ARENA_BAD_ARGUMENT);
        return NULL;
    }
    if (len == SIZE_MAX) {
        arena_fail(arena, XR_ARENA_OVERFLOW);
        return NULL;
    }
    char *copy = arena_bump(arena, len + 1);
    if (!copy) return NULL;
    if (len) memcpy(copy, str, len);

    copy[len] = '\0';
    return copy;
}
