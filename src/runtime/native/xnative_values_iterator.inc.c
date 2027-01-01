/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_values_iterator.inc.c - Iterator handles that own the body of a generator
 *
 * KEY CONCEPT:
 *   The Iterator holds at most one element that its body yielded. The body
 *   runs only while someone pulls, on the task of the consumer, and a wait in
 *   it is a wait of that task: the pull parks and passes every wake on. A
 *   String Rune cursor keeps one immutable String and advances its byte offset
 *   in place.
 */
#include "xray_native_iterator.h"

typedef enum {
    ITERATOR_READY, ITERATOR_CACHED,
    /* The body ended, by itself or with the business error in ELEMENT. While
     * it runs, a pull of its own finds the Iterator done as well. */
    ITERATOR_DONE, ITERATOR_FAILED
} NativeIteratorPhase;

typedef struct NativeIterator {
    XrtManagedHeader header;
    XrtProducer *producer; /* NULL once the body ended, or for a String. */
    const XrtStringBacking *text;
    size_t byte_cursor;
    XrtTaskResult element;
    NativeIteratorPhase phase;
} NativeIterator;

/* A pull whose body waits. It keeps the Iterator until its answer. */
typedef struct IteratorWait {
    NativeIterator *iterator;
    int64_t skip;
    XrtExecutionFailure failure;
    bool masked; /* The cleanup mask of the consumer. */
} IteratorWait;

static void iterator_element_drop_within(NativeIterator *iterator, XrtManagedHeader *dying) {
    XrtTaskResult element = iterator->element;
    iterator->element = (XrtTaskResult){0};
    if (xrt_task_managed_kind(element.kind) || element.kind == XRT_TASK_ERROR)
        xrt_managed_drop_within(dying, element.managed);
}
static void iterator_element_drop(NativeIterator *iterator) {
    iterator_element_drop_within(iterator, NULL);
}
static void iterator_end_within(NativeIterator *iterator, XrtManagedHeader *dying) {
    const XrtStringBacking *text = iterator->text;
    iterator->phase = ITERATOR_DONE;
    iterator->text = NULL;
    if (text) xrt_managed_drop((XrtManagedHeader *)text);
    if (iterator->producer) xrt_producer_close(iterator->producer);
    iterator_element_drop_within(iterator, dying);
}
static void iterator_end(NativeIterator *iterator) {
    iterator_end_within(iterator, NULL);
}
static void iterator_drop(XrtManagedHeader *owner, void *context) {
    (void)context;
    NativeIterator *iterator = (NativeIterator *)owner;
    if (iterator->producer) xrt_producer_release(iterator->producer);
    iterator_end_within(iterator, owner);
}
static const XrtRuntimeTypeSpec iterator_spec = {
    .fixed_size = sizeof(NativeIterator), .alignment = _Alignof(NativeIterator),
    .capacity_offset = SIZE_MAX, .drop_payload = iterator_drop
};

XR_FUNCDEF bool xrt_native_iterator_matches(const XrtManagedHeader *owner) {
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
static NativeIterator *iterator_new(uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    struct XrtNativeValues *values = native_family(exec, source);
    XrtManagedStatus status = native_iterator_ops(values);
    /* A cleared payload is a READY Iterator over nothing. */
    XrtManagedPending pending = {0};
    XrtManagedHeader *made = NULL;
    if (status == XRT_MANAGED_OK) status = xrt_managed_prepare(values->iterator_ops, sizeof(NativeIterator), &pending);
    if (status == XRT_MANAGED_OK) status = xrt_managed_commit(&pending, &made);
    if (status != XRT_MANAGED_OK) xrt_fatal_managed(exec, status, source);
    return (NativeIterator *)made;
}
XRAY_API XrtManagedHeader *xrt_native_generator_owned_new(XrtNativeTaskOwnedStart start,
    XrtGeneratorArguments arguments, uint32_t source) {
    XRT_PROVEN(start && (!arguments.context || (arguments.drop && arguments.publish)),
        "a generator names its start and what its arguments need");
    XrtProducer *producer = xrt_producer_new(start, arguments, source);
    NativeIterator *iterator = iterator_new(source);
    xrt_producer_own(producer, &iterator->producer);
    return &iterator->header;
}
XRAY_API XrtManagedHeader *xrt_native_iterator_rune_new(const XrtStringBacking *text, uint32_t source) {
    XRT_PROVEN(xrt_backing_string_matches((const XrtManagedHeader *)text), "a rune iterator walks a String");
    NativeIterator *iterator = iterator_new(source);
    if (!xrt_managed_retain((XrtManagedHeader *)text))
        xrt_fatal_managed(xrt_exec_current(), XRT_MANAGED_REFCOUNT, source);
    iterator->text = text;
    return &iterator->header;
}

static void iterator_rune(NativeIterator *iterator, uint32_t source) {
    uint32_t rune = 0;
    bool has = false;
    XrtManagedStatus status = xrt_string_backing_rune_next(iterator->text, &iterator->byte_cursor, &rune, &has);
    if (status != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), status, source);
    if (has) {
        iterator->element = (XrtTaskResult){.kind=XRT_TASK_VALUE, .value=rune};
        iterator->phase = ITERATOR_CACHED;
    } else iterator_end(iterator);
}
/* Runs the body until the element after *SKIP others, its end, or a wait, for
 * which it answers true and leaves the step. A failed body leaves its failure
 * pending. */
static bool iterator_run(NativeIterator *iterator, int64_t *skip, XrtTaskResult input, XrtTaskStep *step) {
    for (;;) {
        iterator->phase = ITERATOR_DONE;
        *step = xrt_producer_run(iterator->producer, input);
        if (step->wait_for && step->wait_for != XRT_TASK_PRODUCED) return true;
        if (!step->wait_for) {
            iterator_end(iterator);
            return false;
        }
        iterator->element = step->result;
        iterator->phase = step->result.kind == XRT_TASK_ERROR ? ITERATOR_FAILED : ITERATOR_CACHED;
        if (iterator->phase == ITERATOR_FAILED || !*skip) return false;
        --*skip;
        iterator_element_drop(iterator);
        input = (XrtTaskResult){.kind=XRT_TASK_VALUE};
    }
}

typedef struct IteratorWake {
    IteratorWait *request;
    XrtTaskResult input;
    XrtTaskStep step;
    bool waits;
} IteratorWake;
static void iterator_wake(void *context) {
    IteratorWake *wake = context;
    wake->waits = iterator_run(wake->request->iterator, &wake->request->skip, wake->input, &wake->step);
}
static void iterator_wait_describe(XrtNativeWait *wait, const XrtTaskStep *step) {
    wait->ready = step->wait_for;
    wait->cancel_masked = step->cancel_masked;
    wait->completion_only = step->completion_only;
    wait->source_id = step->wait_source;
}
/* The task resumes with the mask of the body, and the consumer goes on with
 * its own. */
static XrtTaskHandle iterator_wait_resume(XrtNativeWait *wait, XrtTaskResult input) {
    IteratorWait *request = wait->request;
    IteratorWake wake = {.request=request, .input=input};
    if (!xrt_execution_task_guard(iterator_wake, &wake, &request->failure) || !wake.waits) {
        xrt_sched_set_cancel_mask(xrt_execution_tasks(), request->masked);
        return NULL;
    }
    iterator_wait_describe(wait, &wake.step);
    return wait->ready;
}
static void iterator_wait_drop(void *context) {
    IteratorWait *request = context;
    XrtManagedHeader *iterator = &request->iterator->header;
    xrt_execution_failure_drop(&request->failure);
    xrt_native_task_frame_free(request);
    xrt_managed_drop(iterator);
}
static void iterator_wait_begin(XrtNativeWait *wait, NativeIterator *iterator, const XrtTaskStep *step, int64_t skip,
    uint32_t source) {
    static const XrtNativeWaitOps operations = {iterator_wait_resume, iterator_wait_drop};
    XR_CHECK(wait, "only a pull that can park runs a body that waits");
    XrtScheduler *s = xrt_execution_tasks();
    void *memory = NULL;
    XrtManagedStatus status = xrt_sched_frame_allocate(s, sizeof(IteratorWait), &memory);
    if (status == XRT_MANAGED_OK && !xrt_managed_retain(&iterator->header)) status = XRT_MANAGED_REFCOUNT;
    if (status != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), status, source);
    IteratorWait *request = memory;
    *request = (IteratorWait){.iterator=iterator, .skip=skip, .masked=xrt_sched_cancel_masked(s)};
    *wait = (XrtNativeWait){.request=request, .operations=&operations};
    iterator_wait_describe(wait, step);
}
static bool iterator_found(const NativeIterator *iterator, XrtIteratorPull pull, uint32_t source) {
    if (iterator->phase == ITERATOR_CACHED) return true;
    if (iterator->phase == ITERATOR_DONE && pull != XRT_ITERATOR_HAS_NEXT)
        xrt_fatal_static(xrt_exec_current(), XR_ERR_ITERATOR_EXHAUSTED,
            pull == XRT_ITERATOR_NTH ? XR_ERROR_CORE_ITERATOR_EXHAUSTED_NTH_MSG : NULL, source);
    return false;
}
/* The end of a wait. A body that failed fails the pull. */
static bool iterator_wait_finish(XrtNativeWait *wait, XrtIteratorPull pull, uint32_t source) {
    IteratorWait *request = wait->request;
    XrtExecutionFailure failure = request->failure;
    request->failure = (XrtExecutionFailure){0};
    const bool failed = failure.kind != 0;
    if (failed) (void)xrt_fail_rethrow_take(xrt_exec_current(), &failure);
    const bool found = !failed && iterator_found(request->iterator, pull, source);
    xrt_native_wait_drop(wait);
    return found;
}

XRAY_API bool xrt_native_iterator_advance(XrtNativeWait *wait, XrtManagedHeader *owner, XrtIteratorPull pull,
    int64_t skip, uint32_t source) {
    if (wait && wait->request) return iterator_wait_finish(wait, pull, source);
    XRT_PROVEN(xrt_native_iterator_matches(owner), "a pull receives an Iterator");
    NativeIterator *iterator = (NativeIterator *)owner;
    if (XR_UNLIKELY(skip < 0))
        xrt_fatal_static(xrt_exec_current(), XR_ERR_INDEX_OUT_OF_BOUNDS, XR_ERROR_CORE_ITERATOR_NTH_NEGATIVE_MSG, source);
    if (skip && iterator->phase == ITERATOR_CACHED) {
        --skip;
        iterator_element_drop(iterator);
        iterator->phase = ITERATOR_READY;
    }
    if (iterator->phase == ITERATOR_READY && iterator->text) {
        for (iterator_rune(iterator, source); skip && iterator->phase == ITERATOR_CACHED; --skip)
            iterator_rune(iterator, source);
    } else if (iterator->phase == ITERATOR_READY) {
        XrtTaskStep step;
        if (iterator_run(iterator, &skip, (XrtTaskResult){.kind=XRT_TASK_VALUE}, &step)) {
            iterator_wait_begin(wait, iterator, &step, skip, source);
            return false;
        }
        if (xrt_exec_current()->status != XRT_STATUS_OK) return false;
    }
    return iterator_found(iterator, pull, source);
}
XRAY_API bool xrt_native_iterator_failed(const XrtManagedHeader *owner) {
    return ((const NativeIterator *)owner)->phase == ITERATOR_FAILED;
}
XRAY_API int64_t xrt_native_iterator_take_word(XrtManagedHeader *owner) {
    NativeIterator *iterator = (NativeIterator *)owner;
    XRT_PROVEN(iterator->phase == ITERATOR_CACHED && iterator->element.kind == XRT_TASK_VALUE,
        "a word is taken after the pull that found it");
    iterator->phase = ITERATOR_READY;
    return iterator->element.value;
}
XRAY_API XrtManagedHeader *xrt_native_iterator_take_owner(XrtManagedHeader *owner) {
    NativeIterator *iterator = (NativeIterator *)owner;
    XRT_PROVEN(iterator->phase == ITERATOR_CACHED && iterator->element.kind == XRT_TASK_OWNER && iterator->element.managed,
        "an owner is taken after the pull that found it");
    XrtManagedHeader *element = iterator->element.managed;
    iterator->element = (XrtTaskResult){0};
    iterator->phase = ITERATOR_READY;
    return element;
}
XRAY_API XrtManagedHeader *xrt_native_iterator_error(const XrtManagedHeader *owner, uint32_t source) {
    const NativeIterator *iterator = (const NativeIterator *)owner;
    XRT_PROVEN(iterator->phase == ITERATOR_FAILED && iterator->element.managed, "a failed Iterator keeps its error");
    if (!xrt_managed_retain(iterator->element.managed))
        xrt_fatal_managed(xrt_exec_current(), XRT_MANAGED_REFCOUNT, source);
    return iterator->element.managed;
}
XRAY_API void xrt_native_iterator_close(XrtManagedHeader *owner) {
    XRT_PROVEN(xrt_native_iterator_matches(owner), "a close receives an Iterator");
    iterator_end((NativeIterator *)owner);
}
/* A cleanup cannot start a generator, but it can leave one that has started in
 * a variable. The next round finds that one, and the last round finds none. */
XR_FUNC void xrt_native_iterators_end(XrtScheduler *s) {
    XrtModuleState *state = xrt_execution_main_state();
    for (bool found = state != NULL; found && s->main_producers;) {
        XrtManagedPublication walk = {.billing=s->billing};
        XrtManagedStatus status = xrt_module_state_reach(state, &walk);
        XrtManagedHeader **nodes = xrt_managed_reach_nodes(&walk);
        size_t count = 0;
        for (size_t n = 0; status == XRT_MANAGED_OK && n < walk.count; ++n) {
            XrtManagedHeader *owner = nodes[n];
            if (!xrt_native_iterator_matches(owner) || !((NativeIterator *)owner)->producer) continue;
            if (xrt_managed_retain(owner)) nodes[count++] = owner;
            else status = XRT_MANAGED_REFCOUNT;
        }
        for (size_t n = 0; n < count; ++n) {
            iterator_end((NativeIterator *)nodes[n]);
            xrt_managed_drop(nodes[n]);
        }
        xrt_managed_publication_discard(&walk);
        if (status != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), status, 0);
        found = count != 0;
    }
}
/* Moves the body of OWNER, which has not started, into a new Iterator for
 * another task. The expression that made OWNER can hold it for longer than that
 * task lives, and a body ends only on the task that runs it. */
XR_FUNC XrtManagedStatus xrt_native_iterator_move(XrtManagedHeader *owner, uint32_t source,
    XrtManagedHeader **output) {
    NativeIterator *given = (NativeIterator *)owner;
    XrtProducer *producer = given->producer;
    XRT_PROVEN(producer && !*output, "a generator that moves to another task has its body");
    NativeIterator *moved = iterator_new(source);
    given->producer = NULL;
    given->phase = ITERATOR_DONE;
    xrt_producer_own(producer, &moved->producer);
    *output = &moved->header;
    return xrt_producer_publish(producer);
}
