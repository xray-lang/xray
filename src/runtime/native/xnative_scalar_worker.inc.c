/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_scalar_worker.inc.c - Stealable native scalar work
 */
#include "os/os_thread.h"
#include "base/xconstants.h"

typedef struct XrtScalarJob {
    struct XrtScalarJob *previous, *next;
    /* The owner releases the execution pin after settlement. Only the
     * copied argument tail and entry function are visible to an executor. */
    XrtSingleTask *task;
    XrtNativeTaskWorker function;
    XrtNativeTaskOwnedStart owned;
    void *context;
    const int64_t *arguments;
    uint32_t count;
    XrtTaskResult result;
} XrtScalarJob;
typedef struct XrtScalarLane {
    xr_thread_t thread;
    /* Keep one job ready to steal while a prior job is running or awaiting
     * owner settlement. Both live within the same bounded pool allocation. */
    XrtScalarJob jobs[2];
} XrtScalarLane;
typedef struct XrtScalarPool {
    xr_mutex_t lock;
    xr_cond_t work, completion;
    /* A mutex-protected deque. Background executors steal oldest first
     * while the owner can execute the newest item. One producer currently
     * admits work. The mutable scheduler records never enter this deque. */
    XrtScalarJob *oldest, *newest, *done_first, *done_last;
    bool closing;
    uint32_t capacity, created;
    /* Only the owner mutates the free list and the outstanding count. */
    XrtScalarJob *free;
    uint32_t outstanding;
} XrtScalarPool;
_Static_assert(_Alignof(XrtScalarPool)>=_Alignof(XrtScalarLane),
    "worker lanes follow their aligned pool header");
static XrtScalarLane *scalar_lanes(XrtScalarPool *pool) {
    return (XrtScalarLane *)(pool+1);
}

static XrtTaskResult scalar_entry(XrtNativeTaskWorker function, const int64_t *arguments, uint32_t count) {
    return function(arguments,count);
}

static XrtTaskResult scalar_owned_entry(XrtNativeTaskOwnedStart function, void *context) {
    return function(context).result;
}
static XrtTaskResult scalar_execute_job(const XrtScalarJob *job) {
    if (job->owned) return scalar_owned_entry(job->owned,job->context);
    return scalar_entry(job->function,job->arguments,job->count);
}
static void scalar_unlink(XrtScalarPool *pool, XrtScalarJob *job) {
    if (job->previous) job->previous->next=job->next;
    else pool->oldest=job->next;
    if (job->next) job->next->previous=job->previous;
    else pool->newest=job->previous;
    job->next=NULL;
    job->previous=NULL;
}
static void scalar_complete(XrtScalarPool *pool, XrtScalarJob *job, XrtTaskResult result) {
    job->result=result;
    if (pool->done_last) pool->done_last->next=job;
    else pool->done_first=job;
    pool->done_last=job;
    xr_cond_signal(&pool->completion);
}
static void *scalar_worker_main(void *context) {
    XrtScalarPool *pool=context;
    xr_mutex_lock(&pool->lock);
    while (!pool->closing) {
        XrtScalarJob *job=pool->oldest;
        if (!job) {
            xr_cond_wait(&pool->work,&pool->lock);
            continue;
        }
        scalar_unlink(pool,job);
        xr_mutex_unlock(&pool->lock);
        XrtTaskResult result=scalar_execute_job(job);
        xr_mutex_lock(&pool->lock);
        scalar_complete(pool,job,result);
    }
    xr_mutex_unlock(&pool->lock);
    return NULL;
}
static size_t scalar_pool_bytes(uint32_t count) {
    return sizeof(XrtScalarPool)+(size_t)count*sizeof(XrtScalarLane);
}
static void scalar_pool_destroy(XrtBillingOwner *billing, XrtScalarPool *pool) {
    xr_mutex_lock(&pool->lock);
    pool->closing=true;
    xr_cond_broadcast(&pool->work);
    xr_mutex_unlock(&pool->lock);
    for (uint32_t i=0;i<pool->created;++i)
        XR_CHECK(xr_thread_join(scalar_lanes(pool)[i].thread,NULL)==0,"borrowed task arguments outlive their executors");
    xr_cond_destroy(&pool->completion);
    xr_cond_destroy(&pool->work);
    xr_mutex_destroy(&pool->lock);
    xrt_managed_metadata_free(billing,pool,scalar_pool_bytes(pool->capacity));
}
static XrtManagedStatus scalar_pool_prepare(XrtSingleScheduler *s) {
    if (s->scalar_pool) return XRT_MANAGED_OK;
    uint32_t count=s->requested_workers;
    if (count<2 || count>XR_MAX_WORKERS) return XRT_MANAGED_ARGUMENT;
    void *block=NULL;
    XrtManagedStatus status=xrt_managed_metadata_allocate(s->billing,scalar_pool_bytes(count),&block);
    if (status!=XRT_MANAGED_OK) return status;
    XrtScalarPool *pool=block;
    *pool=(XrtScalarPool){.capacity=count};
    xr_mutex_init(&pool->lock);
    xr_cond_init(&pool->work);
    xr_cond_init(&pool->completion);
    for (uint32_t i=0;i<count;++i) {
        XrtScalarLane *lane=&scalar_lanes(pool)[i];
        for (size_t j=0;j<sizeof(lane->jobs)/sizeof(lane->jobs[0]);++j) {
            lane->jobs[j].next=pool->free;
            pool->free=&lane->jobs[j];
        }
    }
    for (uint32_t i=1;i<count;++i) {
        if (!xr_thread_create(&scalar_lanes(pool)[pool->created].thread,scalar_worker_main,pool)) {
            scalar_pool_destroy(s->billing,pool);
            return XRT_MANAGED_OOM;
        }
        ++pool->created;
    }
    s->scalar_pool=pool;
    return XRT_MANAGED_OK;
}
static void scalar_publish(XrtScalarPool *pool, XrtSingleTask *task) {
    XrtScalarJob *job=pool->free;
    pool->free=job->next;
    ++pool->outstanding;
    *job=(XrtScalarJob){.task=task,.function=task->start.leaf,.owned=task->start.owned,.context=task->start.context,
        .arguments=(const int64_t *)(task+1),.count=task->argument_count};
    xr_mutex_lock(&pool->lock);
    job->previous=pool->newest;
    if (pool->newest) pool->newest->next=job;
    else pool->oldest=job;
    pool->newest=job;
    xr_cond_signal(&pool->work);
    xr_mutex_unlock(&pool->lock);
}
/* Cancel wins against stealing under the same lock. Once an executor
 * removes the job, ordinary cooperative scalar code runs to completion. */
static void scalar_cancel_queued(XrtScalarPool *pool, XrtSingleTask *task) {
    xr_mutex_lock(&pool->lock);
    for (XrtScalarJob *job=pool->oldest;job;job=job->next) {
        if (job->task!=task) continue;
        scalar_unlink(pool,job);
        task->cancel_delivered=true;
        scalar_complete(pool,job,(XrtTaskResult){.kind=XRT_TASK_CANCELLED,
            .source_id=task->cancel_source,.cancel_scope=task->cancel_scope});
        break;
    }
    xr_mutex_unlock(&pool->lock);
}
static XrtSingleTask *scalar_reclaim(XrtScalarPool *pool, XrtScalarJob *job, XrtTaskResult *result) {
    XrtSingleTask *task=job->task;
    *result=job->result;
    job->next=pool->free;
    pool->free=job;
    --pool->outstanding;
    return task;
}
/* Reap in publication order. With no ready work on the scheduler, the
 * owner can pop its deque or wait for a running job or timer deadline. */
static XrtSingleTask *scalar_take(XrtScalarPool *pool, bool idle, bool timers, XrtTaskResult *result) {
    if (!pool || !pool->outstanding) return NULL;
    xr_mutex_lock(&pool->lock);
    while (idle && !pool->done_first && !pool->newest) {
        if (timers) {
            (void)xr_cond_wait_for_ns(&pool->completion,&pool->lock,UINT64_C(1000000));
            break;
        }
        xr_cond_wait(&pool->completion,&pool->lock);
    }
    XrtScalarJob *job=pool->done_first;
    if (job) {
        pool->done_first=job->next;
        if (!pool->done_first) pool->done_last=NULL;
    } else if (idle && pool->newest) {
        job=pool->newest;
        scalar_unlink(pool,job);
        xr_mutex_unlock(&pool->lock);
        XrtTaskResult value=scalar_execute_job(job);
        /* Publish under the same lock as thieves. Older completions settle
         * first even when they occurred during the owner's execution. */
        xr_mutex_lock(&pool->lock);
        scalar_complete(pool,job,value);
        job=pool->done_first;
        pool->done_first=job->next;
        if (!pool->done_first) pool->done_last=NULL;
    }
    xr_mutex_unlock(&pool->lock);
    return job ? scalar_reclaim(pool,job,result) : NULL;
}
