/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_values_iterator.inc.c - Iterator handles that own a generator's producer
 *
 * The Iterator caches at most one element. Its producer runs only inside
 * hasNext() or next() on the consumer's thread; a release, from close or
 * from the last drop, frees the producer's state without running its code.
 * A producer never reaches its own Iterator: generator bodies pull no
 * Iterator and hold no managed value across a yield.
 */
#include "xray_native_iterator.h"

enum { ITERATOR_READY, ITERATOR_CACHED, ITERATOR_DONE };

typedef struct NativeIterator {
    XrtManagedHeader header;
    const XrtIteratorProducer *producer;
    void *state;
    int64_t element;
    uint8_t phase;
} NativeIterator;

static void native_iterator_release(NativeIterator *iterator) {
    void *state = iterator->state;
    iterator->state = NULL;
    iterator->phase = ITERATOR_DONE;
    if (state) iterator->producer->release(state);
}
static void iterator_drop(XrtManagedHeader *owner, void *context) {
    (void)context;
    native_iterator_release((NativeIterator *)owner);
}
static void iterator_finish(void *context) {
    /* The state is still here only when no Iterator adopted it. */
    NativeIterator *pending = context;
    if (pending->state) pending->producer->release(pending->state);
}
static const XrtRuntimeTypeSpec iterator_spec = {
    .fixed_size = sizeof(NativeIterator), .alignment = _Alignof(NativeIterator),
    .capacity_offset = SIZE_MAX, .drop_payload = iterator_drop
};

XR_FUNC bool xrt_native_iterator_matches(const XrtManagedHeader *owner) {
    return owner && xrt_managed_layout_matches_static(owner, &iterator_spec);
}
static XrtManagedStatus native_iterator_ops(struct XrtNativeValues *values) {
    if (values->iterator_ops) return XRT_MANAGED_OK;
    XrtRuntimeTypePlan *plan = NULL;
    XrtManagedStatus status = xrt_runtime_type_plan_new_synchronized(values->billing, &iterator_spec, &plan);
    if (status == XRT_MANAGED_OK) status = xrt_managed_ops_bind(values->billing, plan, &values->iterator_ops);
    if (plan) xrt_runtime_type_plan_drop(plan);
    return status;
}
static XrtManagedStatus iterator_initialize(XrtManagedHeader *owner, void *context) {
    NativeIterator *iterator = (NativeIterator *)owner, *pending = context;
    iterator->producer = pending->producer;
    iterator->state = pending->state;
    iterator->element = 0;
    iterator->phase = ITERATOR_READY;
    pending->state = NULL;
    return XRT_MANAGED_OK;
}

XRAY_API void xrt_native_iterator_i64_new(XrtManagedFrame *frame, size_t slot,
    const XrtIteratorProducer *producer, void *state, uint32_t source) {
    NativeIterator pending = {.producer = producer, .state = state};
    if (!producer || !producer->resume || !producer->release || !state) {
        if (producer && producer->release && state) producer->release(state);
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    }
    struct XrtNativeValues *values = native_values(source);
    XrtManagedStatus status = native_iterator_ops(values);
    XrtManagedSlotConstruction init = {.initialize = iterator_initialize, .finish = iterator_finish,
        .context = &pending};
    if (status == XRT_MANAGED_OK)
        status = xrt_managed_slot_construct(frame, slot, values->iterator_ops, sizeof(NativeIterator), &init);
    else iterator_finish(&pending);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}

static NativeIterator *native_iterator(XrtManagedHeader *owner, uint32_t source) {
    if (!xrt_native_iterator_matches(owner)) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    return (NativeIterator *)owner;
}

XRAY_API bool xrt_native_iterator_i64_has_next(XrtManagedHeader *owner, uint32_t source) {
    NativeIterator *iterator = native_iterator(owner, source);
    if (iterator->phase != ITERATOR_READY) return iterator->phase == ITERATOR_CACHED;
    /* A panic in the producer leaves it finished; the state goes at release. */
    iterator->phase = ITERATOR_DONE;
    int64_t element = 0;
    if (iterator->producer->resume(iterator->state, &element)) {
        iterator->element = element;
        iterator->phase = ITERATOR_CACHED;
        return true;
    }
    native_iterator_release(iterator);
    return false;
}
XRAY_API int64_t xrt_native_iterator_i64_next(XrtManagedHeader *owner, uint32_t source) {
    if (!xrt_native_iterator_i64_has_next(owner, source)) xrt_typed_panic(XR_ERR_ITERATOR_EXHAUSTED, source);
    NativeIterator *iterator = (NativeIterator *)owner;
    iterator->phase = ITERATOR_READY;
    return iterator->element;
}
XRAY_API int64_t xrt_native_iterator_i64_nth(XrtManagedHeader *owner, int64_t index, uint32_t source) {
    if (index < 0)
        xrt_static_panic(XR_ERR_INDEX_OUT_OF_BOUNDS, XR_ERROR_CORE_ITERATOR_NTH_NEGATIVE_MSG, source);
    NativeIterator *iterator = native_iterator(owner, source);
    for (;;) {
        if (!xrt_native_iterator_i64_has_next(owner, source))
            xrt_static_panic(XR_ERR_ITERATOR_EXHAUSTED, XR_ERROR_CORE_ITERATOR_EXHAUSTED_NTH_MSG, source);
        iterator->phase = ITERATOR_READY;
        if (!index) return iterator->element;
        --index;
    }
}
XRAY_API void xrt_native_iterator_i64_close(XrtManagedHeader *owner, uint32_t source) {
    native_iterator_release(native_iterator(owner, source));
}

/* A producer's state and a parked body's frame belong to its Iterator. A
 * managed owner keeps the Iterator, and a panic can leave that owner for
 * execution teardown, after the scheduler has freed its own task frames. So
 * these frames come from the execution's metadata, which teardown retires
 * only after every managed owner is gone. */
typedef union GeneratorFrame {
    struct { XrtBillingOwner *billing; size_t bytes; } info;
    XrMaxAlignment alignment;
} GeneratorFrame;

XRAY_API void *xrt_native_generator_frame_allocate(size_t size, uint32_t source) {
    struct XrtNativeValues *values = native_values(source);
    if (!size || size > SIZE_MAX - sizeof(GeneratorFrame)) xrt_native_managed_failure(XRT_MANAGED_OVERFLOW, source);
    void *block = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(values->billing, sizeof(GeneratorFrame) + size, &block);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    GeneratorFrame *frame = block;
    frame->info.billing = values->billing;
    frame->info.bytes = sizeof(GeneratorFrame) + size;
    memset(frame + 1, 0, size);
    return frame + 1;
}
XRAY_API void xrt_native_generator_frame_free(void *payload) {
    if (!payload) return;
    GeneratorFrame *frame = (GeneratorFrame *)payload - 1;
    xrt_managed_metadata_free(frame->info.billing, frame, frame->info.bytes);
}

/* A native generator body: its start runs it to the first yield, and each
 * later step resumes the frame that yield left. */
typedef struct NativeStepProducer {
    XrtGeneratorStart start;
    XrtNativeTaskOwnedStart start_arguments;
    XrtTaskStep parked;
    uint32_t count, retained;
    union {
        int64_t scalars[XRT_GENERATOR_ARGUMENTS];
        XrtTaskArgument typed[XRT_GENERATOR_ARGUMENTS];
    } arguments;
} NativeStepProducer;

static bool native_step_resume(void *context, int64_t *element) {
    NativeStepProducer *producer = context;
    XrtTaskStep next;
    if (producer->start_arguments) {
        XrtNativeTaskOwnedStart start = producer->start_arguments;
        producer->start_arguments = NULL;
        next = start(producer->arguments.typed);
    } else if (producer->start) {
        XrtGeneratorStart start = producer->start;
        producer->start = NULL;
        next = start(producer->arguments.scalars, producer->count);
    } else {
        next = producer->parked.resume(producer->parked.frame, (XrtTaskResult){.kind = XRT_TASK_VALUE});
    }
    XR_CHECK(!next.wait_for && !!next.frame == !!next.drop_frame && !!next.frame == !!next.resume,
        "a generator step either yields its frame or returns");
    if (producer->parked.drop_frame &&
        (producer->parked.frame != next.frame || producer->parked.drop_frame != next.drop_frame))
        producer->parked.drop_frame(producer->parked.frame);
    producer->parked = next.frame ? next : (XrtTaskStep){0};
    if (!next.frame) return false;
    *element = next.result.value;
    return true;
}
static void native_step_release(void *context) {
    NativeStepProducer *producer = context;
    if (producer->parked.drop_frame) producer->parked.drop_frame(producer->parked.frame);
    for (uint32_t a = 0; a < producer->retained; ++a)
        if (producer->arguments.typed[a].kind == XRT_TASK_ARGUMENT_STRING)
            xrt_managed_drop(producer->arguments.typed[a].as.managed);
    xrt_native_generator_frame_free(producer);
}
static const XrtIteratorProducer native_step_producer = {native_step_resume, native_step_release};

XRAY_API void xrt_native_generator_i64_new(XrtManagedFrame *frame, size_t slot, XrtGeneratorStart start,
    const int64_t *arguments, uint32_t count, uint32_t source) {
    if (!start || count > XRT_GENERATOR_ARGUMENTS || (count && !arguments))
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    NativeStepProducer *producer = xrt_native_generator_frame_allocate(sizeof(*producer), source);
    producer->start = start;
    producer->count = count;
    if (count) memcpy(producer->arguments.scalars, arguments, (size_t)count * sizeof(*arguments));
    xrt_native_iterator_i64_new(frame, slot, &native_step_producer, producer, source);
}

XRAY_API void xrt_native_generator_arguments_new(XrtManagedFrame *frame, size_t slot,
    XrtNativeTaskOwnedStart start, const XrtTaskArgument *arguments, uint32_t count, uint32_t source) {
    if (!start || !count || count > XRT_GENERATOR_ARGUMENTS || !arguments)
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    for (uint32_t a = 0; a < count; ++a)
        if (arguments[a].kind != XRT_TASK_ARGUMENT_I64 &&
            (arguments[a].kind != XRT_TASK_ARGUMENT_STRING || !xrt_backing_string_matches(arguments[a].as.managed)))
            xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    NativeStepProducer *producer = xrt_native_generator_frame_allocate(sizeof(*producer), source);
    producer->start_arguments = start;
    for (uint32_t a = 0; a < count; ++a) {
        if (arguments[a].kind == XRT_TASK_ARGUMENT_STRING && !xrt_managed_retain(arguments[a].as.managed)) {
            native_step_release(producer);
            xrt_native_managed_failure(XRT_MANAGED_REFCOUNT, source);
        }
        producer->arguments.typed[producer->retained++] = arguments[a];
    }
    xrt_native_iterator_i64_new(frame, slot, &native_step_producer, producer, source);
}
