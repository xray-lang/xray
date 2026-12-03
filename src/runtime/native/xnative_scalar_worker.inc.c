/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_scalar_worker.inc.c - One additional executor for closed scalar work
 */
#include "os/os_thread.h"

typedef enum ScalarJobState { SCALAR_IDLE, SCALAR_POSTED, SCALAR_DONE } ScalarJobState;
typedef struct XrtScalarWorker {
    xr_thread_t thread;
    xr_mutex_t lock;
    xr_cond_t wake;
    ScalarJobState state;
    bool closing;
    XrtNativeTaskWorker function;
    const int64_t *arguments;
    uint32_t count;
    XrtTaskResult result;
    /* Only the scheduler owner touches the task. Its execution pin protects the
     * immutable argument tail until completion, even if its handle is dropped. */
    XrtSingleTask *task;
} XrtScalarWorker;

static XrtTaskResult scalar_entry(XrtNativeTaskWorker function, const int64_t *arguments, uint32_t count) {
    return function(arguments,count);
}

static void *scalar_worker_main(void *context) {
    XrtScalarWorker *w=context;
    xr_mutex_lock(&w->lock);
    for (;;) {
        while (w->state!=SCALAR_POSTED && !w->closing) xr_cond_wait(&w->wake,&w->lock);
        if (w->closing) break;
        XrtNativeTaskWorker fn=w->function;
        const int64_t *args=w->arguments;
        uint32_t count=w->count;
        xr_mutex_unlock(&w->lock);
        XrtTaskResult result=scalar_entry(fn,args,count);
        xr_mutex_lock(&w->lock);
        w->result=result;
        w->state=SCALAR_DONE;
        xr_cond_signal(&w->wake);
    }
    xr_mutex_unlock(&w->lock);
    return NULL;
}

static XrtManagedStatus scalar_worker_prepare(XrtSingleScheduler *s) {
    if (s->scalar_worker) return XRT_MANAGED_OK;
    void *block=NULL;
    XrtManagedStatus status=xrt_managed_metadata_allocate(s->billing,sizeof(XrtScalarWorker),&block);
    if (status!=XRT_MANAGED_OK) return status;
    XrtScalarWorker *w=block;
    *w=(XrtScalarWorker){0};
    xr_mutex_init(&w->lock);
    xr_cond_init(&w->wake);
    if (!xr_thread_create(&w->thread,scalar_worker_main,w)) {
        xr_cond_destroy(&w->wake);
        xr_mutex_destroy(&w->lock);
        xrt_managed_metadata_free(s->billing,w,sizeof(*w));
        return XRT_MANAGED_OOM;
    }
    s->scalar_worker=w;
    return XRT_MANAGED_OK;
}

static void scalar_worker_publish(XrtScalarWorker *w, XrtSingleTask *t) {
    w->task=t;
    xr_mutex_lock(&w->lock);
    w->function=t->start.leaf;
    w->count=t->argument_count;
    w->arguments=(const int64_t *)(t+1);
    w->state=SCALAR_POSTED;
    xr_cond_signal(&w->wake);
    xr_mutex_unlock(&w->lock);
}

/* Without a runnable owner task, either wait for the result or revisit timer
 * deadlines within one timer tick. Spurious wakeups are harmless. */
static XrtSingleTask *scalar_worker_take(XrtScalarWorker *w, bool wait, bool timers, XrtTaskResult *result) {
    if (!w || !w->task) return NULL;
    xr_mutex_lock(&w->lock);
    if (wait && w->state!=SCALAR_DONE) {
        if (timers) (void)xr_cond_wait_for_ns(&w->wake,&w->lock,UINT64_C(1000000));
        else while (w->state!=SCALAR_DONE) xr_cond_wait(&w->wake,&w->lock);
    }
    XrtSingleTask *t=NULL;
    if (w->state==SCALAR_DONE) {
        t=w->task;
        w->task=NULL;
        *result=w->result;
        w->state=SCALAR_IDLE;
    }
    xr_mutex_unlock(&w->lock);
    return t;
}

static void scalar_worker_dispose(XrtSingleScheduler *s) {
    XrtScalarWorker *w=s->scalar_worker;
    if (!w) return;
    xr_mutex_lock(&w->lock);
    w->closing=true;
    xr_cond_signal(&w->wake);
    xr_mutex_unlock(&w->lock);
    XR_CHECK(xr_thread_join(w->thread,NULL)==0,"all borrowed task arguments retire after their executor");
    xr_cond_destroy(&w->wake);
    xr_mutex_destroy(&w->lock);
    xrt_managed_metadata_free(s->billing,w,sizeof(*w));
    s->scalar_worker=NULL;
}
