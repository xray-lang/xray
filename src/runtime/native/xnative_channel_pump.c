/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_channel_pump.c - The pump tasks behind produce and merge
 *
 * KEY CONCEPT:
 *   A pump moves elements from one source into a stream: produce pulls an
 *   Iterator, merge receives from one of its source streams. An element is one
 *   word or one counted reference, in the source as in the stream, so a pump
 *   hands it on as it is. Each pump owns its source and one reference to the
 *   stream's sender, so the stream closes once every pump has finished.
 *   Releasing every receiver ends a pump at its next send, which releases its
 *   source without running more of it. A panic in a pump ends the process, as
 *   in any other task.
 */
#include "xnative_channel.h"
#include "xnative_task.h"
#include "xnative_execution.h"
#include "xnative_status.h"
#include "xray_native_channel.h"
#include "xray_native_iterator.h"
#include "xray_native_values.h"
#include "xnative_values.h"
#include "xnative_value.h"
#include "base/xchecks.h"

/* A pulled element. TAKEN names the owner of a reference until its send. */
typedef struct PumpElement {
    int64_t word;
    XrtManagedHeader *taken;
} PumpElement;
typedef struct ChannelPump {
    XrtBillingOwner *billing;
    XrtManagedHeader *source, *sender;
    XrtChannelI64Wait wait;
    XrtNativeWait pull; /* Of an Iterator whose body waits. */
    PumpElement element;
    uint32_t source_id;
    /* The elements are counted references rather than words. */
    bool owners;
    /* The source is an Iterator rather than a receiver. */
    bool iterator;
    /* An element is pulled and waits for its send. */
    bool holding;
    /* The parked operation is the receive from the source. */
    bool receiving;
    /* A step returned this frame: the scheduler frees it after the last step
     * as the step's frame, otherwise it frees it as the start context. */
    bool parked;
} ChannelPump;

/* The source goes before the sender, so an Iterator's producer is released
 * before the stream can close. */
static void pump_release(ChannelPump *pump) {
    xrt_native_channel_i64_wait_drop(&pump->wait);
    xrt_native_wait_drop(&pump->pull);
    XrtManagedHeader *source = pump->source, *sender = pump->sender, *taken = pump->element.taken;
    pump->source = pump->sender = pump->element.taken = NULL;
    if (taken) xrt_managed_drop(taken);
    if (source) xrt_managed_drop(source);
    if (sender) xrt_managed_drop(sender);
}
static void pump_free(void *frame) {
    ChannelPump *pump = frame;
    pump_release(pump);
    xrt_managed_metadata_free(pump->billing, pump, sizeof(*pump));
}
/* The scheduler drops the start context after the first step, and when the
 * task never runs. Once a step has returned the frame, it is that step's. */
static void pump_start_drop(void *frame) {
    ChannelPump *pump = frame;
    if (!pump->parked) pump_free(pump);
}
/* A step that ends the task lets go of what the pump holds; the scheduler
 * frees the frame itself after the step. */
static void pump_leave(ChannelPump *pump) {
    pump_release(pump);
}

typedef struct PumpTurn {
    ChannelPump *pump;
    XrtTaskResult dependency;
    XrtTaskStep step;
} PumpTurn;

static XrtTaskStep pump_resume(void *frame, XrtTaskResult dependency);
static XrtTaskStep pump_park_pull(ChannelPump *pump) {
    pump->parked = true;
    return (XrtTaskStep){.wait_for=pump->pull.ready, .resume=pump_resume, .frame=pump, .drop_frame=pump_free,
        .cancel_masked=pump->pull.cancel_masked, .completion_only=pump->pull.completion_only,
        .wait_source=pump->pull.source_id};
}
static XrtTaskStep pump_park(ChannelPump *pump) {
    pump->parked = true;
    return (XrtTaskStep){.wait_for=pump->wait.ready, .resume=pump_resume, .frame=pump,
        .drop_frame=pump_free, .cancel_masked=pump->wait.masked, .wait_source=pump->source_id};
}
static XrtTaskStep pump_done(ChannelPump *pump) {
    pump_leave(pump);
    return (XrtTaskStep){.result.kind=XRT_TASK_VALUE};
}
/* What a send or a receive of the pump answers. */
typedef struct PumpAnswer {
    uint32_t tag;
    PumpElement element;
} PumpAnswer;
static PumpAnswer pump_word_answer(XrtChannelI64Result result) {
    return (PumpAnswer){.tag=(uint32_t)result.tag, .element.word=result.value};
}
static PumpAnswer pump_owner_answer(XrtChannelOwnerResult result) {
    return (PumpAnswer){.tag=result.tag, .element.taken=result.value};
}
static PumpAnswer pump_receive(ChannelPump *pump, XrtScheduler *scheduler) {
    return pump->owners ?
        pump_owner_answer(xrt_native_channel_owner_recv_begin_status(scheduler, pump->source, &pump->wait, pump->source_id)) :
        pump_word_answer(xrt_native_channel_i64_recv_begin_status(scheduler, pump->source, &pump->wait, pump->source_id));
}
/* The send takes the element over, and one that finds the stream closed
 * answers with it. */
static PumpAnswer pump_send(ChannelPump *pump, XrtScheduler *scheduler) {
    const PumpElement element = pump->element;
    pump->element = (PumpElement){0};
    return pump->owners ?
        pump_owner_answer(xrt_native_channel_owner_send_begin_status(scheduler, pump->sender, element.taken, &pump->wait,
            pump->source_id)) :
        pump_word_answer(xrt_native_channel_i64_send_begin_status(scheduler, pump->sender, element.word, &pump->wait,
            pump->source_id));
}
static PumpAnswer pump_finish(ChannelPump *pump) {
    return pump->owners ? pump_owner_answer(xrt_native_channel_owner_finish_status(&pump->wait, pump->source_id)) :
        pump_word_answer(xrt_native_channel_i64_finish_status(&pump->wait, pump->source_id));
}
/* One turn: finish the parked operation, then pull and send until a send or
 * receive parks or the source ends. A failure returns with it pending. */
static void pump_turn(void *context) {
    PumpTurn *turn = context;
    ChannelPump *pump = turn->pump;
    XrtScheduler *scheduler = xrt_execution_tasks();
    if (pump->pull.ready) {
        xrt_native_wait_resume(&pump->pull, turn->dependency);
        if (pump->pull.ready) {
            turn->step = pump_park_pull(pump);
            return;
        }
    }
    if (pump->wait.ready) {
        if (xrt_native_task_result_status(turn->dependency, pump->source_id)) return;
        const PumpAnswer answer = pump_finish(pump);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return;
        pump->element = answer.element;
        /* A source that ended or a stream nobody reads ends the pump. */
        if (answer.tag) {
            turn->step = pump_done(pump);
            return;
        }
        pump->holding = pump->receiving;
        pump->receiving = false;
    }
    for (;;) {
        if (!pump->holding) {
            if (pump->iterator) {
                bool more = xrt_native_iterator_advance(&pump->pull, pump->source, XRT_ITERATOR_HAS_NEXT, 0,
                    pump->source_id);
                if (xrt_exec_current()->status != XRT_STATUS_OK) return;
                if (pump->pull.ready) {
                    turn->step = pump_park_pull(pump);
                    return;
                }
                if (!more) {
                    turn->step = pump_done(pump);
                    return;
                }
                if (pump->owners) pump->element.taken = xrt_native_iterator_take_owner(pump->source);
                else pump->element.word = xrt_native_iterator_take_word(pump->source);
            } else {
                const PumpAnswer answer = pump_receive(pump, scheduler);
                if (xrt_exec_current()->status != XRT_STATUS_OK) return;
                if (pump->wait.ready) {
                    pump->receiving = true;
                    turn->step = pump_park(pump);
                    return;
                }
                if (answer.tag) {
                    turn->step = pump_done(pump);
                    return;
                }
                pump->element = answer.element;
            }
            pump->holding = true;
        }
        const PumpAnswer sent = pump_send(pump, scheduler);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return;
        pump->element = sent.element;
        if (pump->wait.ready) {
            turn->step = pump_park(pump);
            return;
        }
        if (sent.tag) {
            turn->step = pump_done(pump);
            return;
        }
        pump->holding = false;
    }
}
/* The source of a stream raises no business error, so a turn fails only when
 * the pump is cancelled. */
static XrtTaskStep pump_run(ChannelPump *pump, XrtTaskResult dependency) {
    PumpTurn turn = {.pump=pump, .dependency=dependency};
    XrtExecutionFailure failure = {0};
    if (xrt_execution_task_guard(pump_turn, &turn, &failure)) return turn.step;
    pump_leave(pump);
    (void)xrt_fail_rethrow_take(xrt_exec_current(), &failure);
    return (XrtTaskStep){.failed=true};
}
static XrtTaskStep pump_resume(void *frame, XrtTaskResult dependency) {
    return pump_run(frame, dependency);
}
static XrtTaskStep pump_start(void *context) {
    return pump_run(context, (XrtTaskResult){.kind=XRT_TASK_VALUE});
}

static const char PUMP_NAME[] = "produce";
static const char FORWARD_NAME[] = "merge";

/* Spawns one pump, which gets the body of an Iterator or a new reference to a
 * receiver, and a new reference to sender. The handle goes to the stream, which
 * keeps it until the stream is gone. */
static XrtManagedStatus pump_spawn(XrtScheduler *scheduler, XrtManagedHeader *source, bool iterator,
    XrtManagedHeader *sender, uint32_t source_id, XrtTaskHandle *empty) {
    void *memory = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(scheduler->billing, sizeof(ChannelPump), &memory);
    if (status != XRT_MANAGED_OK) return status;
    ChannelPump *pump = memory;
    *pump = (ChannelPump){.billing=scheduler->billing, .source_id=source_id, .iterator=iterator,
        .owners=xrt_channel_endpoint_owner_plan(sender, true) != NULL};
    if (iterator) status = xrt_native_iterator_move(source, source_id, &pump->source);
    else if (xrt_managed_retain(source)) pump->source = source;
    else status = XRT_MANAGED_REFCOUNT;
    if (status == XRT_MANAGED_OK && xrt_managed_retain(sender)) pump->sender = sender;
    else if (status == XRT_MANAGED_OK) status = XRT_MANAGED_REFCOUNT;
    if (status != XRT_MANAGED_OK) {
        pump_free(pump);
        return status;
    }
    XrtManagedPublication publication = {.billing=scheduler->billing};
    (void)xrt_managed_publication_add(&publication, pump->source);
    (void)xrt_managed_publication_add(&publication, sender);
    status = xrt_managed_publication_commit(&publication);
    if (status != XRT_MANAGED_OK) {
        pump_free(pump);
        return status;
    }
    const char *name = iterator ? PUMP_NAME : FORWARD_NAME;
    uint32_t length = (uint32_t)(iterator ? sizeof(PUMP_NAME) : sizeof(FORWARD_NAME)) - 1u;
    /* A failed spawn drops the start context, and the pump with it. */
    return xrt_sched_spawn_owned(scheduler, pump_start, pump, pump_start_drop, 0, source_id, name, length,
        NULL, empty);
}

/* The stream's sender belongs to its pumps alone and the creator gets only
 * the receiver, so the stream ends once the last pump does. Its messages are
 * those of PLAN, or of the builtin KIND without one. */
static XrtManagedHeader *stream_open(int64_t capacity, XrtValueKind kind, const XrtValuePlan *plan,
    XrtManagedHeader *const *sources, uint32_t count, bool iterator, uint32_t source) {
    XrtScheduler *s = xrt_execution_tasks();
    XRT_PROVEN(s, "a stream opens on an execution that runs tasks");
    XrtManagedStatus status = s->billing ? XRT_MANAGED_OK : xrt_native_values_prepare(s->values, &s->billing);
    XrtManagedHeader *sender = NULL, *receiver = NULL;
    if (status == XRT_MANAGED_OK)
        status = xrt_native_values_channel_new(xrt_value_root_current(source), kind, plan, capacity, source,
            &sender, &receiver);
    XrtTaskHandle handles[XRT_STREAM_SOURCES] = {0};
    uint32_t spawned = 0;
    while (status == XRT_MANAGED_OK && spawned < count) {
        status = pump_spawn(s, sources[spawned], iterator, sender, source, &handles[spawned]);
        if (status == XRT_MANAGED_OK) ++spawned;
    }
    /* Adoption releases the handles when it fails. Pumps already running
     * end at their next send once the receiver is gone. */
    if (status == XRT_MANAGED_OK) status = xrt_channel_stream_adopt(receiver, handles, count);
    else for (uint32_t i = 0; i < spawned; ++i) xrt_managed_drop(handles[i]);
    if (sender) xrt_managed_drop(sender);
    if (status != XRT_MANAGED_OK) {
        if (receiver) xrt_managed_drop(receiver);
        xrt_fatal_managed(xrt_exec_current(), status, source);
    }
    return receiver;
}

XR_FUNC XrtManagedHeader *xrt_channel_produce(int64_t capacity, XrtManagedHeader *iterator, XrtValueKind kind,
    const XrtValuePlan *element, uint32_t source) {
    XRT_PROVEN(xrt_native_iterator_matches(iterator), "produce receives an Iterator");
    return stream_open(capacity, kind, element, &iterator, 1, true, source);
}
XRAY_API XrtManagedHeader *xrt_native_channel_produce(int64_t capacity, XrtManagedHeader *iterator,
    XrtValueKind element, uint32_t source) {
    return xrt_channel_produce(capacity, iterator, element, NULL, source);
}
XRAY_API XrtManagedHeader *xrt_native_channel_owner_produce(int64_t capacity, XrtManagedHeader *iterator,
    const XrtValueImage *image, uint32_t element, uint32_t source) {
    return xrt_channel_produce(capacity, iterator, XRT_VALUE_KIND_COUNT,
        xrt_native_values_channel_message(image, element, source), source);
}
/* The messages of a receiver: counted references, or the words of scalars. */
static const XrtValuePlan *stream_messages(const XrtManagedHeader *receiver) {
    const XrtValuePlan *owners = xrt_channel_endpoint_owner_plan(receiver, false);
    return owners ? owners : xrt_channel_endpoint_i64_plan(receiver, XRT_VALUE_RECEIVER_I64);
}
XRAY_API XrtManagedHeader *xrt_native_channel_merge(XrtManagedHeader *const *receivers, uint32_t count,
    uint32_t source) {
    XRT_PROVEN(receivers && count && count <= XRT_STREAM_SOURCES, "merge receives the admitted number of receivers");
    const XrtValuePlan *plan = stream_messages(receivers[0]);
    XRT_PROVEN(plan, "merge forwards the messages of its receivers");
    return stream_open(0, XRT_VALUE_KIND_COUNT, plan, receivers, count, false, source);
}
