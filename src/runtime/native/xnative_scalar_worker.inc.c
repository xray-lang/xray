/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_scalar_worker.inc.c - Stealable native scalar work
 */
#include "os/os_thread.h"
#include "base/xconstants.h"

#include "runtime/native/xnative_scalar_deque.h"

typedef struct XrtScalarLane {
    xr_thread_t thread;
    struct XrtScalarPool *pool;
    XrtScalarDeque ready;
    uint32_t victim_seed;
    /* Keep one job ready to steal while a prior job is running or awaiting
     * owner settlement. Both live within the same bounded pool allocation. */
    XrtScalarJob jobs[2];
} XrtScalarLane;
typedef struct XrtScalarPool {
    xr_mutex_t lock;
    xr_cond_t work, completion;
    /* Publication, stealing, cancellation and completion share this lock.
     * A task record stays on the scheduler owner throughout execution. */
    XrtScalarJob *done_first, *done_last;
    uint32_t queued;
    bool closing;
    uint32_t capacity, created;
    /* Only the owner mutates the free list and the outstanding count. */
    XrtScalarJob *free;
    uint32_t outstanding;
#if XR_SCHEDULER_TRACE
    XrtSingleScheduler *trace_owner;
#endif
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
#if XR_SCHEDULER_TRACE
    scheduler_trace_start(job->trace, true);
#endif
    if (!job->owned) return scalar_entry(job->function,job->arguments,job->count);
    if (!job->atomic) return scalar_owned_entry(job->owned,job->context);
    XrtTaskStep step = job->owned(job->context);
    XR_CHECK(!step.wait_for && !step.resume && !step.frame && !step.drop_frame &&
        ((step.result.kind == XRT_TASK_VALUE && !step.result.failure) || step.result.failure),
        "an atomic step publishes only its synchronous scalar or failure");
    return step.result;
}
/* Prefer local work. After a miss, start at a different victim and visit
 * each lane at most once. The queued count avoids empty-pool scans. */
static XrtScalarJob *scalar_claim(XrtScalarLane *lane) {
    XrtScalarPool *pool=lane->pool;
    if (!pool->queued) return NULL;
    XrtScalarJob *job=lane->ready.newest;
    if (job) scalar_unlink(&lane->ready,job);
    else {
        lane->victim_seed=lane->victim_seed*UINT32_C(1664525)+UINT32_C(1013904223);
        uint32_t index=(uint32_t)(((uint64_t)lane->victim_seed*pool->capacity)>>32);
        for (uint32_t n=0;n<pool->capacity;++n) {
            XrtScalarDeque *victim=&scalar_lanes(pool)[index].ready;
            if (victim->count) {
                job=scalar_steal(victim,&lane->ready);
                break;
            }
            if (++index==pool->capacity) index=0;
        }
    }
    XR_CHECK(job,"a published job belongs to a runnable deque");
    --pool->queued;
    return job;
}
static void scalar_complete(XrtScalarPool *pool, XrtScalarJob *job, XrtTaskResult result) {
    job->result=result;
    if (pool->done_last) pool->done_last->next=job;
    else pool->done_first=job;
    pool->done_last=job;
    xr_cond_signal(&pool->completion);
}
static void *scalar_worker_main(void *context) {
    XrtScalarLane *lane=context;
    XrtScalarPool *pool=lane->pool;
    xr_mutex_lock(&pool->lock);
    while (!pool->closing) {
        XrtScalarJob *job=scalar_claim(lane);
        if (!job) {
            xr_cond_wait(&pool->work,&pool->lock);
            continue;
        }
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
        XR_CHECK(xr_thread_join(scalar_lanes(pool)[i+1].thread,NULL)==0,"borrowed task arguments outlive their executors");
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
#if XR_SCHEDULER_TRACE
    pool->trace_owner = s;
#endif
    xr_mutex_init(&pool->lock);
    xr_cond_init(&pool->work);
    xr_cond_init(&pool->completion);
    for (uint32_t i=0;i<count;++i) {
        XrtScalarLane *lane=&scalar_lanes(pool)[i];
        *lane=(XrtScalarLane){.pool=pool,.victim_seed=i+1};
        for (size_t j=0;j<sizeof(lane->jobs)/sizeof(lane->jobs[0]);++j) {
            lane->jobs[j].next=pool->free;
            pool->free=&lane->jobs[j];
        }
    }
    for (uint32_t i=1;i<count;++i) {
        XrtScalarLane *lane=&scalar_lanes(pool)[i];
        if (!xr_thread_create(&lane->thread,scalar_worker_main,lane)) {
            scalar_pool_destroy(s->billing,pool);
            return XRT_MANAGED_OOM;
        }
        ++pool->created;
    }
    s->scalar_pool=pool;
    return XRT_MANAGED_OK;
}
static void scalar_publish(XrtScalarPool *pool, XrtSingleTask *task) {
    if (task->parallel_atomic) xrt_atomic_task_publish_arguments(task->start.context);
    XrtScalarJob *job=pool->free;
    pool->free=job->next;
    ++pool->outstanding;
    *job=(XrtScalarJob){.task=task,.function=task->start.leaf,.owned=task->start.owned,.context=task->start.context,
        .arguments=(const int64_t *)(task+1),.count=task->argument_count,.atomic=task->parallel_atomic};
#if XR_SCHEDULER_TRACE
    job->trace = scheduler_trace_row(pool->trace_owner, task->id);
#endif
    xr_mutex_lock(&pool->lock);
    scalar_push(&scalar_lanes(pool)[0].ready,job);
    ++pool->queued;
    xr_cond_signal(&pool->work);
    xr_mutex_unlock(&pool->lock);
}
/* Cancel wins against stealing under the same lock. Once an executor
 * removes the job, ordinary cooperative scalar code runs to completion. */
static void scalar_cancel_queued(XrtScalarPool *pool, XrtSingleTask *task) {
    xr_mutex_lock(&pool->lock);
    for (uint32_t i=0;i<pool->capacity && pool->queued;++i) {
        XrtScalarDeque *deque=&scalar_lanes(pool)[i].ready;
        for (XrtScalarJob *job=deque->oldest;job;job=job->next) {
            if (job->task!=task) continue;
            scalar_unlink(deque,job);
            --pool->queued;
            task->cancel_delivered=true;
            scalar_complete(pool,job,(XrtTaskResult){.kind=XRT_TASK_CANCELLED,
                .source_id=task->cancel_source,.cancel_scope=task->cancel_scope});
            xr_mutex_unlock(&pool->lock);
            return;
        }
    }
    xr_mutex_unlock(&pool->lock);
}
static XrtSingleTask *scalar_reclaim(XrtScalarPool *pool, XrtScalarJob *job, XrtTaskResult *result) {
    XrtSingleTask *task=job->task;
    *result=job->result;
    if (job->atomic && result->failure) {
        if (!xrt_execution_failure_copy(result->failure,&task->failure)) {
            task->failure = (XrtExecutionFailure){.kind=XRT_FAILURE_VALUE,.detail.value={.status=XR_XIR_VALUE_REFCOUNT_LIMIT}};
            *result = xrt_task_failure_result(&task->failure);
        } else result->failure = &task->failure;
    }
    job->next=pool->free;
    pool->free=job;
    --pool->outstanding;
    return task;
}
/* Reap in publication order. With no other work or deadline, the owner
 * can pop its deque or wait for a running job. */
static XrtSingleTask *scalar_take(XrtScalarPool *pool, bool idle, XrtTaskResult *result) {
    if (!pool || !pool->outstanding) return NULL;
    xr_mutex_lock(&pool->lock);
    while (idle && !pool->done_first && !pool->queued)
        xr_cond_wait(&pool->completion,&pool->lock);
    XrtScalarJob *job=pool->done_first;
    if (job) {
        pool->done_first=job->next;
        if (!pool->done_first) pool->done_last=NULL;
    } else if (idle && pool->queued) {
        job=scalar_claim(&scalar_lanes(pool)[0]);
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

/* A driver that cannot help with a scalar job waits for work to settle.
 * A pending timer bounds the wait even if the job itself needs its wake. */
static void scalar_wait_for_worker(XrtScalarPool *pool, bool timers) {
    xr_mutex_lock(&pool->lock);
    if (!pool->done_first) {
        if (timers) (void)xr_cond_wait_for_ns(&pool->completion,&pool->lock,UINT64_C(1000000));
        else xr_cond_wait(&pool->completion,&pool->lock);
    }
    xr_mutex_unlock(&pool->lock);
}
