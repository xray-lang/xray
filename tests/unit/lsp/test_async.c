/* xray - Copyright (c) 2026 Xinglei Xu. Licensed under the MIT License.
 *
 * test_async.c - The one queue: order, cancellation, wakes and the end of the worker
 */
#include "app/lsp/xlsp_async.h"
#include "base/xmalloc.h"
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>
#define CHECK(c) do {if(!(c)){fprintf(stderr,"%d: %s\n",__LINE__,#c);exit(1);}}while(0)
typedef union AsyncBlock {long double alignment;void *pointer_alignment;size_t bytes;} AsyncBlock;
static _Atomic size_t allocation_calls,allocation_live,allocation_bytes;
static size_t allocation_fail=SIZE_MAX;
static void *owner_malloc(size_t bytes) {
    size_t site=atomic_fetch_add(&allocation_calls,1);
    if(site==allocation_fail)return NULL;
    CHECK(bytes<=SIZE_MAX-sizeof(AsyncBlock));
    AsyncBlock *block=xr_malloc(sizeof(*block)+bytes);if(!block)return NULL;
    block->bytes=bytes;atomic_fetch_add(&allocation_live,1);atomic_fetch_add(&allocation_bytes,bytes);
    return block+1;
}
static void *owner_calloc(size_t count,size_t bytes) {
    CHECK(!count||bytes<=SIZE_MAX/count);void *out=owner_malloc(count*bytes);
    if(out)memset(out,0,count*bytes);
    return out;
}
static void owner_free(void *pointer) {
    if(!pointer)return;
    AsyncBlock *block=(AsyncBlock *)pointer-1;
    CHECK(atomic_load(&allocation_live));atomic_fetch_sub(&allocation_live,1);
    atomic_fetch_sub(&allocation_bytes,block->bytes);xr_free(block);
}
#pragma push_macro("xr_malloc")
#pragma push_macro("xr_calloc")
#pragma push_macro("xr_free")
#undef xr_malloc
#undef xr_calloc
#undef xr_free
#define xr_malloc(n) owner_malloc(n)
#define xr_calloc(n,s) owner_calloc(n,s)
#define xr_free(p) owner_free(p)
#include "app/lsp/xlsp_async.c"
#if XR_OS_WINDOWS
#include "os/win/thread_win.c"
#else
#include "os/unix/thread_unix.c"
#endif
#pragma pop_macro("xr_free")
#pragma pop_macro("xr_calloc")
#pragma pop_macro("xr_malloc")
_Static_assert(_Alignof(AsyncBlock)>=_Alignof(XrLspAsync),"Allocator prefix must preserve worker alignment");
_Static_assert(_Alignof(AsyncBlock)>=_Alignof(XrLspTask),"Allocator prefix must preserve task alignment");
typedef struct OwnerTask {
    XrLspTask *task;
    _Atomic bool started,release;
    bool expect_null;
    unsigned executions,completions;
} OwnerTask;
static unsigned completion_order;
static void task_init(OwnerTask *owner,bool expect_null) {
    memset(owner,0,sizeof(*owner));
    atomic_init(&owner->started,false);atomic_init(&owner->release,false);owner->expect_null=expect_null;
}
static void owner_execute(void *data) {
    OwnerTask *owner=data;CHECK(owner->task->data==owner&&owner->task->task_id);
    ++owner->executions;atomic_store(&owner->started,true);
    while(!atomic_load(&owner->release)&&!xlsp_task_is_cancelled(owner->task))xr_thread_yield();
    owner->task->result=owner->task;
}
static void owner_complete(void *data,void *result) {
    OwnerTask *owner=data;CHECK(owner->task->data==owner&&!owner->completions);
    owner->completions=++completion_order;
    CHECK(owner->expect_null?result==NULL:result==owner->task);
}
static bool owner_submit(XrLspAsync *async,OwnerTask *owner) {
    owner->task=xlsp_task_new(owner_execute,owner_complete,owner);
    if(!owner->task)return false;
    CHECK(xlsp_async_submit(async,owner->task));return true;
}
static void owner_started(OwnerTask *owner) {
    while(!atomic_load(&owner->started))xr_thread_yield();
}
static void owner_wait(XrLspAsync *async,OwnerTask *owner) {
    while(!owner->completions)CHECK(xlsp_async_wait(async,XLSP_WAIT_FOREVER)==XLSP_WAIT_COMPLETED);
}
static void queue_end(XrLspAsync *async) {
    xlsp_async_free(async);CHECK(!atomic_load(&allocation_live)&&!atomic_load(&allocation_bytes));
}
/* The second task waits behind the first one, which runs until it is stopped. */
static bool owner_cycle(bool shutdown) {
    XrLspAsync *async=xlsp_async_new();if(!async)return false;
    CHECK(xlsp_async_wait(async,0)==XLSP_WAIT_TIMEOUT);
    OwnerTask first,second;task_init(&first,true);task_init(&second,true);
    bool admitted=owner_submit(async,&first);
    if(admitted) {
        owner_started(&first);admitted=owner_submit(async,&second);
        if(admitted&&!shutdown) {
            /* A waiting task is complete at once, though the worker is busy. */
            CHECK(xlsp_async_cancel_task(async,second.task->task_id));owner_wait(async,&second);
            CHECK(!first.completions&&xlsp_async_cancel_task(async,first.task->task_id));owner_wait(async,&first);
            CHECK(first.executions==1&&!second.executions&&xlsp_async_wait(async,0)==XLSP_WAIT_TIMEOUT);
        }
    }
    queue_end(async);
    CHECK(!first.task||first.completions);CHECK(!second.task||second.completions);return admitted;
}
static void owner_order(void) {
    XrLspAsync *async=xlsp_async_new();CHECK(async);
    OwnerTask tasks[3];completion_order=0;
    for(unsigned i=0;i<3;++i){task_init(&tasks[i],false);atomic_store(&tasks[i].release,true);CHECK(owner_submit(async,&tasks[i]));}
    owner_wait(async,&tasks[2]);
    for(unsigned i=0;i<3;++i)CHECK(tasks[i].executions==1&&tasks[i].completions==i+1);
    queue_end(async);
}
static void owner_id_boundary(void) {
    XrLspAsync *async=xlsp_async_new();CHECK(async);
    OwnerTask first;task_init(&first,false);atomic_store(&first.release,true);
    CHECK(!xlsp_async_cancel_task(async,0)&&!xlsp_async_cancel_task(async,1));
    async->next_task_id=UINT64_MAX-1;CHECK(owner_submit(async,&first));CHECK(first.task->task_id==UINT64_MAX-1);
    XrLspTask *extra=xlsp_task_new(owner_execute,owner_complete,&first);CHECK(extra);
    CHECK(!xlsp_async_submit(async,extra)&&!extra->task_id);xlsp_task_free(extra);
    owner_wait(async,&first);CHECK(!xlsp_async_cancel_task(async,UINT64_MAX-1));queue_end(async);
}
typedef struct Poster {XrLspAsync *async;OwnerTask *tasks;} Poster;
static void *poster_main(void *data) {
    Poster *poster=data;
    for(unsigned i=0;i<3;++i)xlsp_async_post(poster->async,poster->tasks[i].task);
    xlsp_async_wake(poster->async);return NULL;
}
/* Another thread posts completions. They come in their order and never touch
 * the worker, which is busy all the time. */
static void posted_order(void) {
    XrLspAsync *async=xlsp_async_new();CHECK(async);
    OwnerTask busy,posted[3];task_init(&busy,true);CHECK(owner_submit(async,&busy));owner_started(&busy);
    completion_order=0;
    for(unsigned i=0;i<3;++i) {
        task_init(&posted[i],false);posted[i].task=xlsp_task_new(NULL,owner_complete,&posted[i]);
        CHECK(posted[i].task);posted[i].task->result=posted[i].task;
    }
    Poster poster={async,posted};xr_thread_t thread;CHECK(xr_thread_create(&thread,poster_main,&poster));
    for(unsigned i=0;i<3;++i)owner_wait(async,&posted[i]);
    CHECK(xlsp_async_wait(async,XLSP_WAIT_FOREVER)==XLSP_WAIT_WOKEN&&xlsp_async_wait(async,0)==XLSP_WAIT_TIMEOUT);
    CHECK(!xr_thread_join(thread,NULL));
    for(unsigned i=0;i<3;++i)CHECK(!posted[i].executions&&posted[i].completions==i+1);
    /* Wakes are not counted, and one before the wait is not lost. */
    xlsp_async_wake(async);xlsp_async_wake(async);
    CHECK(xlsp_async_wait(async,XLSP_WAIT_FOREVER)==XLSP_WAIT_WOKEN&&xlsp_async_wait(async,1000)==XLSP_WAIT_TIMEOUT);
    queue_end(async);CHECK(busy.completions);
}
int main(void) {
    owner_order();owner_id_boundary();posted_order();CHECK(owner_cycle(false));
    atomic_store(&allocation_calls,0);CHECK(owner_cycle(true));size_t sites=atomic_load(&allocation_calls);CHECK(sites);
    for(size_t i=0;i<sites;++i) {
        atomic_store(&allocation_calls,0);allocation_fail=i;CHECK(!owner_cycle(true));
        CHECK(atomic_load(&allocation_calls)>=i+1&&!atomic_load(&allocation_live)&&!atomic_load(&allocation_bytes));
    }
    allocation_fail=SIZE_MAX;
    for(unsigned i=0;i<32;++i){CHECK(owner_cycle(false));CHECK(owner_cycle(true));}
    return 0;
}
