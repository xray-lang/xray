/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xray_native_iterator.h - Iterator handles over a generator's producer
 *
 * An Iterator owns its producer. hasNext() runs the producer to its next
 * yield and caches the element; repeated calls keep the cache. next() takes
 * the cached element, or advances first, and panics with E0432 once the
 * producer has returned. Dropping or closing an Iterator releases the
 * producer without running any of its remaining code.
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

struct XrtManagedFrame;

/* One backend's suspended producer. resume runs it to its next yield and
 * reports the element, or returns false once its body has returned. release
 * frees a producer that will never run again; it runs no language code. */
typedef struct XrtIteratorProducer {
    bool (*resume)(void *state, int64_t *element);
    void (*release)(void *state);
} XrtIteratorProducer;

/* Construct an Iterator in the frame slot. It owns the state from here on,
 * also when construction fails. */
XRAY_API void xrt_native_iterator_producer_new(struct XrtManagedFrame *frame, size_t slot, bool rune,
    const XrtIteratorProducer *producer, void *state, uint32_t source_id);
XRAY_API bool xrt_native_iterator_i64_has_next(XrtManagedHeader *iterator, uint32_t source_id);
XRAY_API int64_t xrt_native_iterator_i64_next(XrtManagedHeader *iterator, uint32_t source_id);
XRAY_API int64_t xrt_native_iterator_i64_nth(XrtManagedHeader *iterator, int64_t index, uint32_t source_id);
/* Release the producer now; the Iterator then reports no further element. */
XRAY_API void xrt_native_iterator_i64_close(XrtManagedHeader *iterator, uint32_t source_id);
XRAY_API bool xrt_native_iterator_matches(const XrtManagedHeader *owner);

/* A native generator body compiled as a step function. A yield returns a
 * step whose frame continues the body and whose result value is the element;
 * a step without a frame has returned. Generators in this form never wait. */
typedef XrtTaskStep (*XrtGeneratorStart)(const int64_t *arguments, uint32_t count);
#define XRT_GENERATOR_ARGUMENTS 8u
/* Zeroed storage for a producer's state or a parked body's frame. It lives
 * as long as the Iterator that owns it, also past the scheduler's teardown. */
XRAY_API void *xrt_native_generator_frame_allocate(size_t size, uint32_t source_id);
XRAY_API void xrt_native_generator_frame_free(void *frame);
XRAY_API void xrt_native_generator_scalars_new(struct XrtManagedFrame *frame, size_t slot, bool rune, XrtGeneratorStart start,
    const int64_t *arguments, uint32_t count, uint32_t source_id);
XRAY_API void xrt_native_generator_arguments_new(struct XrtManagedFrame *frame, size_t slot, bool rune,
    XrtNativeTaskOwnedStart start, const XrtTaskArgument *arguments, uint32_t count, uint32_t source_id);

#ifdef __cplusplus
}
#endif
#endif
