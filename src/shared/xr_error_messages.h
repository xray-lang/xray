/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xr_error_messages.h - Runtime-neutral user-visible error message constants.
 */

#ifndef XR_ERROR_MESSAGES_H
#define XR_ERROR_MESSAGES_H

#define XR_ERROR_CORE_STRING_SLICE_RANGE_MSG "string slice range is invalid"
#define XR_ERROR_CORE_BYTE_ARRAY_REPEAT_FROM_OOB_MSG "Array<u8>.repeatFrom range/grow failed"
#define XR_ERROR_CORE_ITERATOR_EXHAUSTED_NEXT_MSG                                                  \
    "Iterator.next() on an exhausted iterator: every next() must follow a hasNext() that "         \
    "returned true"
#define XR_ERROR_CORE_ITERATOR_EXHAUSTED_NTH_MSG                                                   \
    "Iterator.nth(index) ran past the end: the iterator was exhausted before reaching index"
#define XR_ERROR_CORE_ITERATOR_NTH_NEGATIVE_MSG "Iterator.nth index must be non-negative"

/* The exit status after a panic in the cleanup of a cancelled task: the
 * deterministic cleanup itself failed, and not only the program. */
#define XR_ERROR_CORE_CLEANUP_PANIC_EXIT 70

/* What an index went past, for a panic that names the index and the length. */
typedef enum XrPanicBounds {
    XR_PANIC_BOUNDS_NONE, XR_PANIC_BOUNDS_ARRAY, XR_PANIC_BOUNDS_RANGE
} XrPanicBounds;

#endif  // XR_ERROR_MESSAGES_H
