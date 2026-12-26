/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xray_native_iterator.h - Iterator handles over a generator's body
 *
 * An Iterator owns the suspended body of its generator, or walks the runes of
 * a String. A pull advances it to an element, which it keeps until the element
 * is taken, so a second look finds the same one. An element is one word or one
 * counted reference, as a channel message is. Closing an Iterator, or dropping
 * its last owner, ends a body that stands at a yield: its cleanups run and its
 * owners go. A body that never ran runs nothing.
 */
#ifndef XRAY_NATIVE_ITERATOR_H
#define XRAY_NATIVE_ITERATOR_H
#include "xray_native_task.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

struct XrtStringBacking;

/* What a pull does when the body has no element left. */
typedef enum XrtIteratorPull {
    XRT_ITERATOR_HAS_NEXT, /* Says so. */
    XRT_ITERATOR_NEXT,     /* Both others end the program with E0432. */
    XRT_ITERATOR_NTH
} XrtIteratorPull;

/* START runs the body to its first yield, its end or a wait. It borrows its
 * arguments until that step returns, and the Iterator keeps them until then. */
XRAY_API XrtManagedHeader *xrt_native_generator_new(XrtNativeTaskOwnedStart start, const XrtTaskArgument *arguments,
    uint32_t count, uint32_t source_id);
/* The same for arguments that the caller packed into CONTEXT, which the
 * Iterator takes over. PUBLISH readies them for another task. */
typedef struct XrtGeneratorArguments {
    void *context;
    void (*drop)(void *context);
    XrtManagedStatus (*publish)(void *context);
} XrtGeneratorArguments;
XRAY_API XrtManagedHeader *xrt_native_generator_owned_new(XrtNativeTaskOwnedStart start,
    XrtGeneratorArguments arguments, uint32_t source_id);
XRAY_API XrtManagedHeader *xrt_native_iterator_rune_new(const struct XrtStringBacking *text, uint32_t source_id);

/* Skips SKIP elements and finds the next one: true when the Iterator holds it.
 * WAIT is that of a native operation, or NULL when no body of this kind of
 * Iterator waits. False with a pending failure ends the pull. */
XRAY_API bool xrt_native_iterator_advance(XrtNativeWait *wait, XrtManagedHeader *iterator, XrtIteratorPull pull,
    int64_t skip, uint32_t source_id);
/* The body ended with a business error, which every later pull finds again. */
XRAY_API bool xrt_native_iterator_failed(const XrtManagedHeader *iterator);
/* Moves out the element that the last pull found. */
XRAY_API int64_t xrt_native_iterator_take_word(XrtManagedHeader *iterator);
XRAY_API XrtManagedHeader *xrt_native_iterator_take_owner(XrtManagedHeader *iterator);
/* The Array whose only row is the error, with one new reference. */
XRAY_API XrtManagedHeader *xrt_native_iterator_error(const XrtManagedHeader *iterator, uint32_t source_id);
XRAY_API void xrt_native_iterator_close(XrtManagedHeader *iterator);
XRAY_API bool xrt_native_iterator_matches(const XrtManagedHeader *owner);

#ifdef __cplusplus
}
#endif
#endif
