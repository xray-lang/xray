/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_channel_pump.c - The pump tasks behind produce and merge
 *
 * KEY CONCEPT:
 *   A pump moves i64 elements from one source into a stream: produce pulls an
 *   Iterator, merge receives from one of its source streams. Each pump owns
 *   its source and one reference to the stream's sender, so the stream closes
 *   once every pump has finished. A pump that fails leaves a copy of its
 *   failure on the stream before it lets go of the sender, and the consumer
 *   that reads the end raises it. Releasing every receiver ends a pump at its
 *   next send, which releases its source without running more of it.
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

typedef struct ChannelPump {
    XrtBillingOwner *billing;
    XrtManagedHeader *source, *sender;
    XrtChannelI64Wait wait;
    XrtNativeWait pull; /* Of an Iterator whose body waits. */
    int64_t element;
    uint32_t index, source_id;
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
    XrtManagedHeader *source = pump->source, *sender = pump->sender;
    pump->source = pump->sender = NULL;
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
        XrtChannelI64Result answer = xrt_native_channel_i64_finish_status(&pump->wait, pump->source_id);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return;
        /* A source that ended or a stream nobody reads ends the pump. */
        if (answer.tag) {
            turn->step = pump_done(pump);
            return;
        }
        pump->holding = pump->receiving;
        if (pump->receiving) pump->element = answer.value;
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
                pump->element = xrt_native_iterator_take_word(pump->source);
            } else {
                XrtChannelI64Result answer = xrt_native_channel_i64_recv_begin_status(scheduler, pump->source,
                    &pump->wait, pump->source_id);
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
                pump->element = answer.value;
            }
            pump->holding = true;
        }
        XrtChannelI64Result sent = xrt_native_channel_i64_send_begin_status(scheduler, pump->sender, pump->element,
            &pump->wait, pump->source_id);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return;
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
/* A cancellation ends the pump quietly. Any other failure is the stream's:
 * it is left on the stream before the sender goes, then the task fails with
 * it, so a failure nobody reads is still reported. */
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

/* Spawns one pump that takes over source and one new reference to sender.
 * The handle goes to the stream, which keeps it until the stream is gone. */
static XrtManagedStatus pump_spawn(XrtScheduler *scheduler, XrtManagedHeader *source, bool iterator,
    XrtManagedHeader *sender, uint32_t index, uint32_t source_id, XrtTaskHandle *empty) {
    void *memory = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(scheduler->billing, sizeof(ChannelPump), &memory);
    if (status != XRT_MANAGED_OK) return status;
    ChannelPump *pump = memory;
    *pump = (ChannelPump){.billing=scheduler->billing, .index=index, .source_id=source_id, .iterator=iterator};
    if (!xrt_managed_retain(source)) {
        pump_free(pump);
        return XRT_MANAGED_REFCOUNT;
    }
    pump->source = source;
    if (!xrt_managed_retain(sender)) {
        pump_free(pump);
        return XRT_MANAGED_REFCOUNT;
    }
    pump->sender = sender;
    if (iterator) status = xrt_native_iterator_publish(source);
    if (status != XRT_MANAGED_OK) {
        pump_free(pump);
        return status;
    }
    XrtManagedPublication publication = {.billing=scheduler->billing};
    (void)xrt_managed_publication_add(&publication, source);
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

XR_UNUSED static bool stream_sources_match(XrtManagedHeader *const *sources, uint32_t count, bool iterator) {
    for (uint32_t i = 0; i < count; ++i)
        if (iterator ? !xrt_native_iterator_matches(sources[i]) :
            !xrt_channel_endpoint_matches(sources[i], XRT_VALUE_RECEIVER_I64)) return false;
    return true;
}

/* The stream's sender belongs to its pumps alone and the creator gets only
 * the receiver, so the stream ends once the last pump does. */
static XrtManagedHeader *stream_open(int64_t capacity,
    XrtManagedHeader *const *sources, uint32_t count, bool iterator, uint32_t source) {
    XrtScheduler *s = xrt_execution_tasks();
    XRT_PROVEN(s && count && count <= XRT_STREAM_SOURCES && sources && stream_sources_match(sources, count, iterator),
        "a stream opens on its execution from one to the admitted number of sources of its kind");
    XrtManagedStatus status = s->billing ? XRT_MANAGED_OK : xrt_native_values_prepare(s->values, &s->billing);
    const XrtChannelTypes *types = NULL;
    XrtValuePlan *element = NULL;
    if (status == XRT_MANAGED_OK)
        status = xrt_native_values_channel_i64(xrt_value_root_current(source), &types, &element);
    XrtChannelPair pair = {0};
    if (status == XRT_MANAGED_OK) status = xrt_channel_new(types, element, capacity, source, &pair);
    XrtTaskHandle handles[XRT_STREAM_SOURCES] = {0};
    uint32_t spawned = 0;
    while (status == XRT_MANAGED_OK && spawned < count) {
        status = pump_spawn(s, sources[spawned], iterator, pair.sender, spawned + 1u, source, &handles[spawned]);
        if (status == XRT_MANAGED_OK) ++spawned;
    }
    /* Adoption releases the handles when it fails. Pumps already running
     * end at their next send once the receiver is gone. */
    if (status == XRT_MANAGED_OK) status = xrt_channel_stream_adopt(pair.receiver, s, handles, count);
    else for (uint32_t i = 0; i < spawned; ++i) (void)xrt_sched_unwind_release(s, handles[i]);
    xrt_managed_drop(pair.sender);
    if (status != XRT_MANAGED_OK) {
        xrt_managed_drop(pair.receiver);
        xrt_fatal_managed(xrt_exec_current(), status, source);
    }
    return pair.receiver;
}

XRAY_API XrtManagedHeader *xrt_native_channel_produce_i64(int64_t capacity, XrtManagedHeader *iterator,
    uint32_t source) {
    return stream_open(capacity, &iterator, 1, true, source);
}
XRAY_API XrtManagedHeader *xrt_native_channel_merge_i64(XrtManagedHeader *const *receivers, uint32_t count,
    uint32_t source) {
    return stream_open(0, receivers, count, false, source);
}
