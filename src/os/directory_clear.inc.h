/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * directory_clear.inc.h - Walk that removes everything below one directory
 *
 * KEY CONCEPT:
 *   A platform names each entry relative to the open directory that holds it.
 *   It defines ClearDirectory, CLEAR_SEPARATOR, clear_handle and clear_close
 *   before this file, and clear_take and clear_leave after it.
 */
#ifndef XR_OS_DIRECTORY_CLEAR_INTERNAL_H
#define XR_OS_DIRECTORY_CLEAR_INTERNAL_H
#include "os_directory_owned.h"
#include "../base/xio_policy.inc.h"
#include <stdlib.h>

typedef struct ClearLevel {
    ClearDirectory directory;
    /* The entry in the level above, which owns the text. The first has none. */
    const char *name;
    XrOsDirectoryText *names;
    size_t count;
    size_t capacity;
    size_t next;
} ClearLevel;

typedef struct ClearWork {
    XrIoContext io;
    bool (*current)(void *context);
    ClearLevel *levels;
    size_t depth;
    size_t capacity;
    int64_t reason;
    XrOsDirectoryText left;
    /* The way back is lost, so nothing above can be reached safely. */
    bool stopped;
} ClearWork;

/* Removes an entry, or opens it as the next level when it is a directory. */
static void clear_take(ClearWork *work, const char *name);
/* Removes the innermost directory, whose content has been visited. */
static void clear_leave(ClearWork *work);

static ClearLevel *clear_top(ClearWork *work) {
    return &work->levels[work->depth - 1];
}

static bool clear_current(ClearWork *work) {
    if (work->io.status != XR_OS_IO_OK) return false;
    return !work->current || work->current(work->io.policy->context) || io_status(&work->io, XR_OS_IO_CANCELLED);
}

/* A larger copy of an array, or NULL with the reason in the status. */
static void *clear_grown(ClearWork *work, void *items, size_t used, size_t *capacity, size_t size) {
    if (*capacity > SIZE_MAX / 2 / size) {
        io_status(&work->io, XR_OS_IO_OVERFLOW);
        return NULL;
    }
    const size_t wanted = *capacity ? *capacity * 2 : 16;
    void *larger = io_alloc(&work->io, wanted * size);
    if (!larger) {
        io_status(&work->io, XR_OS_IO_BAD_ARGUMENT);
        return NULL;
    }
    if (used) memcpy(larger, items, used * size);
    io_free(&work->io, items);
    *capacity = wanted;
    return larger;
}

/* Keeps the refusal just recorded and the entry it is about, or the innermost
 * directory itself without a name, unless there was an earlier one. */
static void clear_keep(ClearWork *work, const char *name) {
    if (work->io.status != XR_OS_IO_OK || work->reason != XR_IO_DONE) return;
    work->reason = xr_io_refusal();
    size_t length = name ? strlen(name) + 1 : 0;
    for (size_t n = 1; n < work->depth; ++n) length += strlen(work->levels[n].name) + 1;
    if (!length) return;
    char *text = io_alloc(&work->io, length);
    if (!text) {
        io_status(&work->io, XR_OS_IO_BAD_ARGUMENT);
        return;
    }
    size_t end = 0;
    for (size_t n = 1; n <= work->depth; ++n) {
        const char *part = n < work->depth ? work->levels[n].name : name;
        if (!part) break;
        const size_t bytes = strlen(part);
        memcpy(text + end, part, bytes);
        end += bytes;
        text[end++] = CLEAR_SEPARATOR;
    }
    text[length - 1] = 0;
    work->left = (XrOsDirectoryText){text, length - 1};
}

static void clear_forget_names(ClearWork *work, ClearLevel *level) {
    for (size_t n = 0; n < level->count; ++n) io_free(&work->io, level->names[n].bytes);
    io_free(&work->io, level->names);
    level->names = NULL;
    level->count = level->capacity = level->next = 0;
}

static void clear_pop(ClearWork *work) {
    ClearLevel *level = clear_top(work);
    clear_forget_names(work, level);
    clear_close(&level->directory);
    --work->depth;
}

static int clear_order(const void *first, const void *second) {
    return strcmp(((const XrOsDirectoryText *)first)->bytes, ((const XrOsDirectoryText *)second)->bytes);
}

/* Reads every name before the first removal, which may disturb a cursor. */
static void clear_list(ClearWork *work) {
    ClearLevel *level = clear_top(work);
    XrOsDirectoryOwner cursor = {0};
    if (!io_status(&work->io, xr_os_io_directory_borrow(work->io.policy, clear_handle(&level->directory), &cursor)))
        return;
    XrOsIoStatus status;
    for (;;) {
        XrOsDirectoryText name = {0};
        status = xr_os_io_directory_next(&cursor, work->io.policy->context, work->current, &name);
        if (status != XR_OS_IO_OK) break;
        if (level->count == level->capacity) {
            void *larger = clear_grown(work, level->names, level->count, &level->capacity, sizeof(*level->names));
            if (!larger) {
                io_free(&work->io, name.bytes);
                break;
            }
            level->names = larger;
        }
        level->names[level->count++] = name;
    }
    if (status == XR_OS_IO_IO) {
        clear_keep(work, NULL);
        clear_forget_names(work, level);
    } else if (status != XR_OS_IO_END) {
        io_status(&work->io, status);
    }
    (void)xr_os_io_directory_close(&cursor);
    /* The order of a directory is arbitrary, and the first refusal is reported. */
    if (level->count) qsort(level->names, level->count, sizeof(*level->names), clear_order);
}

/* Takes over an open directory as the innermost level. */
static void clear_push(ClearWork *work, ClearDirectory directory, const char *name) {
    if (work->depth == work->capacity) {
        void *larger = clear_grown(work, work->levels, work->depth, &work->capacity, sizeof(*work->levels));
        if (!larger) {
            clear_close(&directory);
            return;
        }
        work->levels = larger;
    }
    work->levels[work->depth++] = (ClearLevel){.directory=directory, .name=name};
    clear_list(work);
}

static XrOsIoStatus clear_run(ClearWork *work, XrOsDirectoryText *left) {
    while (work->depth && !work->stopped && clear_current(work)) {
        ClearLevel *level = clear_top(work);
        if (level->next < level->count) clear_take(work, level->names[level->next++].bytes);
        else if (work->depth > 1) clear_leave(work);
        else break;
    }
    while (work->depth) clear_pop(work);
    io_free(&work->io, work->levels);
    if (work->io.status != XR_OS_IO_OK) {
        io_free(&work->io, work->left.bytes);
        return work->io.status;
    }
    *left = work->left;
    xr_io_refuse(work->reason);
    return XR_OS_IO_OK;
}
#endif
