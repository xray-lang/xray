/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_async.h - The queue the server waits on, and its background worker
 *
 * KEY CONCEPT:
 *   The event thread owns the server and waits for one thing only: the queue
 *   of completions. Work submitted here runs on a background thread and comes
 *   back through that queue, and so does every message that the input thread
 *   reads. A completion runs on the event thread, one per wait.
 */
#ifndef XLSP_ASYNC_H
#define XLSP_ASYNC_H

#include "../../base/xdefs.h"
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct XrLspAsync XrLspAsync;
typedef void (*XrLspTaskFn)(void *data);
/* Receives NULL instead of the result when the task was cancelled or never ran.
 * It owns data in every case. */
typedef void (*XrLspCompleteFn)(void *data, void *result);

typedef struct XrLspTask {
    XrLspTaskFn execute;      // Runs on the worker; NULL for a posted completion
    XrLspCompleteFn complete; // Runs on the event thread
    void *data;
    void *result;             // Written by execute
    uint64_t task_id;         // Nonzero once submitted
    _Atomic bool cancel_requested;
    struct XrLspTask *next;
} XrLspTask;

XR_FUNC XrLspTask *xlsp_task_new(XrLspTaskFn execute, XrLspCompleteFn complete, void *data);
/* Only for a task that no queue owns. The data stays with the caller. */
XR_FUNC void xlsp_task_free(XrLspTask *task);

XR_FUNC XrLspAsync *xlsp_async_new(void);
/* Cancels the work, joins the worker and completes everything that is queued.
 * The other threads that post or wake must have stopped before. */
XR_FUNC void xlsp_async_free(XrLspAsync *async);

/* Gives the task to the worker. Returns its identity, or 0 without taking it. */
XR_FUNC uint64_t xlsp_async_submit(XrLspAsync *async, XrLspTask *task);
/* Queues a completion directly. Any thread may call this; it cannot fail. */
XR_FUNC void xlsp_async_post(XrLspAsync *async, XrLspTask *task);
/* Ends the current or the next wait without a completion. Any thread may call this. */
XR_FUNC void xlsp_async_wake(XrLspAsync *async);

typedef enum XlspWaitResult {
    XLSP_WAIT_TIMEOUT,  // Nothing happened in the given time
    XLSP_WAIT_WOKEN,    // Another thread asked for attention
    XLSP_WAIT_COMPLETED // One completion ran
} XlspWaitResult;
#define XLSP_WAIT_FOREVER UINT64_MAX
/* The event thread waits here and nowhere else. Zero only looks. */
XR_FUNC XlspWaitResult xlsp_async_wait(XrLspAsync *async, uint64_t timeout_ns);

/* A waiting task is completed as cancelled without waiting for the worker. A
 * running one is asked to stop. False when the task is unknown or has ended. */
XR_FUNC bool xlsp_async_cancel_task(XrLspAsync *async, uint64_t task_id);

static inline bool xlsp_task_is_cancelled(const XrLspTask *task) {
    return atomic_load_explicit(&task->cancel_requested, memory_order_acquire);
}

#endif  // XLSP_ASYNC_H
