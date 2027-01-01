/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_async.c - One lock over the waiting, the running and the finished work
 */
#include "xlsp_async.h"
#include "../../base/xchecks.h"
#include "../../base/xmalloc.h"
#include "../../os/os_thread.h"
#include "../../os/os_time.h"

typedef struct TaskList {
    XrLspTask *head, *tail;
} TaskList;

struct XrLspAsync {
    xr_thread_t worker;
    xr_mutex_t mutex;     // Guards every field below
    xr_cond_t submitted;  // The worker waits here
    xr_cond_t arrived;    // The event thread waits here
    TaskList pending, completed;
    XrLspTask *current;   // Owned by the worker while it runs
    uint64_t next_task_id;
    bool running, woken;
};

static void list_push(TaskList *list, XrLspTask *task) {
    task->next = NULL;
    if (list->tail) list->tail->next = task;
    else list->head = task;
    list->tail = task;
}
static XrLspTask *list_pop(TaskList *list) {
    XrLspTask *task = list->head;
    if (!task) return NULL;
    list->head = task->next;
    if (!list->head) list->tail = NULL;
    task->next = NULL;
    return task;
}
static XrLspTask *list_take(TaskList *list, uint64_t task_id) {
    XrLspTask *previous = NULL;
    for (XrLspTask *task = list->head; task; previous = task, task = task->next) {
        if (task->task_id != task_id) continue;
        if (previous) previous->next = task->next;
        else list->head = task->next;
        if (list->tail == task) list->tail = previous;
        task->next = NULL;
        return task;
    }
    return NULL;
}
static void request_cancel(XrLspTask *task) {
    atomic_store_explicit(&task->cancel_requested, true, memory_order_release);
}
/* The completion may submit, post or cancel, so no lock is held here. */
static void task_finish(XrLspTask *task) {
    task->complete(task->data, xlsp_task_is_cancelled(task) ? NULL : task->result);
    xr_free(task);
}

static void *worker_main(void *context) {
    XrLspAsync *async = context;
    xr_mutex_lock(&async->mutex);
    for (;;) {
        while (async->running && !async->pending.head) xr_cond_wait(&async->submitted, &async->mutex);
        if (!async->running) break;
        XrLspTask *task = list_pop(&async->pending);
        async->current = task;
        xr_mutex_unlock(&async->mutex);
        task->execute(task->data);
        xr_mutex_lock(&async->mutex);
        async->current = NULL;
        list_push(&async->completed, task);
        xr_cond_signal(&async->arrived);
    }
    xr_mutex_unlock(&async->mutex);
    return NULL;
}

XR_FUNC XrLspTask *xlsp_task_new(XrLspTaskFn execute, XrLspCompleteFn complete, void *data) {
    XR_DCHECK(complete != NULL, "a task needs the owner of its data");
    XrLspTask *task = xr_calloc(1, sizeof(*task));
    if (!task) return NULL;
    task->execute = execute;
    task->complete = complete;
    task->data = data;
    atomic_init(&task->cancel_requested, false);
    return task;
}

XR_FUNC void xlsp_task_free(XrLspTask *task) {
    xr_free(task);
}

XR_FUNC XrLspAsync *xlsp_async_new(void) {
    XrLspAsync *async = xr_calloc(1, sizeof(*async));
    if (!async) return NULL;
    xr_mutex_init(&async->mutex);
    xr_cond_init(&async->submitted);
    xr_cond_init(&async->arrived);
    async->next_task_id = 1;
    async->running = true;
    if (xr_thread_create(&async->worker, worker_main, async)) return async;
    xr_cond_destroy(&async->arrived);
    xr_cond_destroy(&async->submitted);
    xr_mutex_destroy(&async->mutex);
    xr_free(async);
    return NULL;
}

XR_FUNC void xlsp_async_free(XrLspAsync *async) {
    if (!async) return;
    xr_mutex_lock(&async->mutex);
    async->running = false;
    if (async->current) request_cancel(async->current);
    xr_cond_signal(&async->submitted);
    xr_mutex_unlock(&async->mutex);
    XR_CHECK(xr_thread_join(async->worker, NULL) == 0, "the worker must stop before its tasks are released");
    /* Nobody else knows the queue any more. Nothing that is left may reach the
     * client, so every completion sees a cancelled task. */
    for (XrLspTask *task; (task = list_pop(&async->completed)) || (task = list_pop(&async->pending));) {
        request_cancel(task);
        task_finish(task);
    }
    xr_cond_destroy(&async->arrived);
    xr_cond_destroy(&async->submitted);
    xr_mutex_destroy(&async->mutex);
    xr_free(async);
}

XR_FUNC uint64_t xlsp_async_submit(XrLspAsync *async, XrLspTask *task) {
    XR_DCHECK(async && task && task->execute && !task->task_id, "only new work can be submitted");
    xr_mutex_lock(&async->mutex);
    uint64_t id = async->next_task_id == UINT64_MAX ? 0 : async->next_task_id++;
    if (id) {
        task->task_id = id;
        list_push(&async->pending, task);
        xr_cond_signal(&async->submitted);
    }
    xr_mutex_unlock(&async->mutex);
    return id;
}

XR_FUNC void xlsp_async_post(XrLspAsync *async, XrLspTask *task) {
    XR_DCHECK(async && task && !task->task_id, "a posted completion never waits for the worker");
    xr_mutex_lock(&async->mutex);
    list_push(&async->completed, task);
    xr_cond_signal(&async->arrived);
    xr_mutex_unlock(&async->mutex);
}

XR_FUNC void xlsp_async_wake(XrLspAsync *async) {
    XR_DCHECK(async != NULL, "only a live queue can be woken");
    xr_mutex_lock(&async->mutex);
    async->woken = true;
    xr_cond_signal(&async->arrived);
    xr_mutex_unlock(&async->mutex);
}

XR_FUNC XlspWaitResult xlsp_async_wait(XrLspAsync *async, uint64_t timeout_ns) {
    XR_DCHECK(async != NULL, "the event thread waits on a live queue");
    uint64_t start = timeout_ns && timeout_ns != XLSP_WAIT_FOREVER ? xr_time_monotonic_ns() : 0;
    xr_mutex_lock(&async->mutex);
    while (!async->completed.head && !async->woken && timeout_ns) {
        if (timeout_ns == XLSP_WAIT_FOREVER) {
            xr_cond_wait(&async->arrived, &async->mutex);
            continue;
        }
        uint64_t elapsed = xr_time_monotonic_ns() - start;
        if (elapsed >= timeout_ns) break;
        (void)xr_cond_wait_for_ns(&async->arrived, &async->mutex, timeout_ns - elapsed);
    }
    XrLspTask *task = list_pop(&async->completed);
    /* A wake may ask for what the completion is about to do, so it stays. */
    bool woken = !task && async->woken;
    if (woken) async->woken = false;
    xr_mutex_unlock(&async->mutex);
    if (!task) return woken ? XLSP_WAIT_WOKEN : XLSP_WAIT_TIMEOUT;
    task_finish(task);
    return XLSP_WAIT_COMPLETED;
}

XR_FUNC bool xlsp_async_cancel_task(XrLspAsync *async, uint64_t task_id) {
    if (!async || !task_id) return false;
    xr_mutex_lock(&async->mutex);
    XrLspTask *task = async->current && async->current->task_id == task_id ? async->current : NULL;
    bool found = task != NULL;
    if (!task) {
        task = list_take(&async->pending, task_id);
        if (task) {
            list_push(&async->completed, task);
            found = true;
        }
    }
    if (task) request_cancel(task);
    xr_mutex_unlock(&async->mutex);
    return found;
}
