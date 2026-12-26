/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_producer.inc.c - The body of a generator, which its consumer runs
 *
 * KEY CONCEPT:
 *   A generator body is a step function like the body of a task, but no
 *   scheduler starts it: whoever pulls an element runs it on the consumer's
 *   own task. A step that stops at a yield names XRT_TASK_PRODUCED and has the
 *   element as its result. Any other step that stops is a wait of the consumer.
 *   An abandoned body receives a cancellation at its yield, so the cleanups it
 *   registered run once and its owners go. The bindings in force where the body
 *   yields leave the consumer's task with it and come back with it.
 *   Those cleanups are ordinary code and may use any variable of a module. A
 *   value that an operation has open is not whole, so a body that is released
 *   there waits until the operation is over.
 */
#include "xray_native_iterator.h"
#include "xnative_module_state.h"

/* How a body that stopped goes on. */
typedef struct ProducerPark {
    XrtTaskHandle wait_for;
    XrtTaskResume resume;
    void *frame;
    XrtTaskFrameDrop drop_frame;
} ProducerPark;

struct XrtProducer {
    XrtTaskFrameDrop retire; /* First, where the disposal of the scheduler reads it. */
    XrtScheduler *scheduler;
    XrtProducer **owner;     /* The one place that names this producer. */
    XrtNativeTaskOwnedStart start;
    XrtGeneratorArguments arguments;
    ProducerPark parked;
    /* What the body has in force while it stands at a yield. */
    XrtTaskBinding *bindings;
    XrtTaskProvide *innermost, *outermost;
    /* The consumer's own, which end where those of the body begin. */
    XrtTaskProvide *enclosing;
    XrtProducer *closing; /* The one released behind this one. */
    bool main;            /* Counted among those of the program root. */
};

/* The place of the provides in force, or NULL when the task never had any. */
static XrtTaskProvide **producer_provides(XrtScheduler *s) {
    XrtTask *task = xrt_task_current(s);
    if (!task || task->root_continuation) return &s->root_provides;
    XrtTaskCold *cold = task_cold_existing(task);
    return cold ? &cold->provides : NULL;
}
static void producer_enter(XrtProducer *p) {
    XrtTaskProvide **innermost = producer_provides(p->scheduler);
    p->enclosing = innermost ? *innermost : NULL;
    if (!p->innermost) return;
    XrtTaskProvide **place = NULL;
    XrtManagedStatus status = binding_provides(p->scheduler, &place);
    if (status != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), status, 0);
    XrtTaskBinding **head = binding_head(p->scheduler, xrt_task_current(p->scheduler));
    p->outermost->outer = *place;
    p->outermost->restored = *head;
    *place = p->innermost;
    *head = p->bindings;
    p->innermost = p->outermost = NULL;
    p->bindings = NULL;
}
static void producer_leave(XrtProducer *p) {
    XrtTaskProvide **innermost = producer_provides(p->scheduler);
    if (!innermost || *innermost == p->enclosing) return;
    XrtTaskProvide *outermost = *innermost;
    while (outermost->outer != p->enclosing) {
        outermost = outermost->outer;
        XR_CHECK(outermost, "the provides of a generator end above those of its consumer");
    }
    XrtTaskBinding **head = binding_head(p->scheduler, xrt_task_current(p->scheduler));
    p->innermost = *innermost;
    p->outermost = outermost;
    p->bindings = *head;
    *innermost = p->enclosing;
    *head = outermost->restored;
    outermost->outer = NULL;
    outermost->restored = NULL;
}
static void producer_bindings_drop(XrtProducer *p) {
    binding_provides_clear(p->scheduler, &p->innermost);
    p->outermost = NULL;
    binding_clear(&p->bindings);
}

static void producer_arguments_drop(XrtProducer *p) {
    const XrtGeneratorArguments arguments = p->arguments;
    p->start = NULL;
    p->arguments = (XrtGeneratorArguments){0};
    if (arguments.context) arguments.drop(arguments.context);
}
static void producer_forget(XrtProducer *p) {
    if (p->main) --p->scheduler->main_producers;
    p->main = false;
}
static void producer_free(XrtProducer *p) {
    if (p->owner) *p->owner = NULL;
    producer_forget(p);
    const ProducerPark parked = p->parked;
    p->parked = (ProducerPark){0};
    if (parked.drop_frame) parked.drop_frame(parked.frame);
    producer_arguments_drop(p);
    producer_bindings_drop(p);
    xrt_native_task_frame_free(p);
}
static void producer_retire(void *frame) {
    producer_free(frame);
}

XR_FUNC XrtProducer *xrt_producer_new(XrtNativeTaskOwnedStart start, XrtGeneratorArguments arguments,
    uint32_t source) {
    XrtScheduler *s = xrt_execution_tasks();
    void *memory = NULL;
    XrtManagedStatus status = xrt_sched_frame_allocate(s, sizeof(XrtProducer), &memory);
    if (status != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), status, source);
    XrtProducer *p = memory;
    *p = (XrtProducer){.retire=producer_retire, .scheduler=s, .start=start, .arguments=arguments,
        .main=xrt_native_task_is_main()};
    s->main_producers += p->main;
    ((XrtTaskFrame *)p - 1)->info.size |= TASK_FRAME_RETIRES;
    return p;
}
XR_FUNC void xrt_producer_own(XrtProducer *p, XrtProducer **owner) {
    p->owner = owner;
    *owner = p;
}
XR_FUNC XrtManagedStatus xrt_producer_publish(XrtProducer *p) {
    XR_CHECK(p->start, "only a generator whose body has not started moves to another task");
    producer_forget(p);
    return p->arguments.context ? p->arguments.publish(p->arguments.context) : XRT_MANAGED_OK;
}

/* A failed step leaves its failure pending and no frame. */
static XrtTaskStep producer_failed(void) {
    return (XrtTaskStep){.failed=true};
}
XR_FUNC XrtTaskStep xrt_producer_run(XrtProducer *p, XrtTaskResult input) {
    const ProducerPark last = p->parked;
    const bool yielded = !last.wait_for || last.wait_for == XRT_TASK_PRODUCED;
    if (yielded) producer_enter(p);
    XrtTaskStep next = last.resume ? last.resume(last.frame, input) : p->start(p->arguments.context);
    if (XR_UNLIKELY(next.failed)) next = producer_failed();
    XRT_PROVEN(!next.wait_for || (next.frame && next.resume && next.drop_frame),
        "a generator body that stops has a frame to go on with");
    p->parked = next.wait_for ? (ProducerPark){next.wait_for, next.resume, next.frame, next.drop_frame} :
        (ProducerPark){0};
    /* The last frame can hold the failure that the result names. */
    if (!next.wait_for && !next.failed && (next.result.failure || next.result.kind == XRT_TASK_CANCELLED)) {
        (void)xrt_task_result_fail(xrt_exec_current(), next.result, next.result.source_id);
        next = producer_failed();
    }
    if (last.drop_frame && (last.frame != next.frame || last.drop_frame != next.drop_frame))
        last.drop_frame(last.frame);
    if (p->start) producer_arguments_drop(p);
    if (!next.wait_for) {
        /* An abandoned region never ended its provides. */
        producer_leave(p);
        producer_bindings_drop(p);
    } else if (next.wait_for == XRT_TASK_PRODUCED) producer_leave(p);
    return next;
}

static void producer_abandon(void *context) {
    XrtTaskStep left = xrt_producer_run(context, (XrtTaskResult){.kind=XRT_TASK_CANCELLED});
    XR_CHECK(left.failed, "a generator that its consumer abandons only runs its cleanups");
}
XR_FUNC void xrt_producer_close(XrtProducer *p) {
    if (p->parked.wait_for == XRT_TASK_PRODUCED && !p->scheduler->disposing) {
        /* The body stops as a cancelled one does, but its consumer goes on: the
         * failure ends here, and no scope of the consumer hears of it. */
        _Atomic(uint16_t) *unwinds = xrt_sched_unwind_count(p->scheduler);
        const uint16_t before = unwinds ? atomic_load_explicit(unwinds, memory_order_relaxed) : 0;
        const bool masked = xrt_sched_cancel_masked(p->scheduler);
        XrtExecutionFailure failure = {0};
        (void)xrt_execution_task_guard(producer_abandon, p, &failure);
        xrt_execution_failure_drop(&failure);
        xrt_sched_set_cancel_mask(p->scheduler, masked);
        if (unwinds) atomic_store_explicit(unwinds, before, memory_order_relaxed);
    }
    producer_free(p);
}
/* Behind the last edit. A cleanup may edit as well and release more bodies,
 * which join the end of the queue. */
static void producers_drain(void) {
    XrtScheduler *s = xrt_execution_tasks();
    if (s->closing_drains) return;
    s->closing_drains = true;
    while (s->closing) {
        XrtProducer *p = s->closing;
        s->closing = p->closing;
        if (!s->closing) s->closing_last = NULL;
        xrt_producer_close(p);
    }
    s->closing_drains = false;
}
XR_FUNC void xrt_producer_release(XrtProducer *p) {
    XrtScheduler *s = p->scheduler;
    if (p->parked.wait_for != XRT_TASK_PRODUCED || s->disposing ||
        !xrt_module_state_defer(xrt_execution_main_state(), producers_drain)) {
        xrt_producer_close(p);
        return;
    }
    *p->owner = NULL;
    p->owner = NULL;
    if (s->closing_last) s->closing_last->closing = p;
    else s->closing = p;
    s->closing_last = p;
}
