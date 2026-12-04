/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "runtime/native/xnative_execution.h"
#include "runtime/native/xnative_task.h"
#include "runtime/native/xnative_task_record.h"
#include "xray_native_channel.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr,"%d: %s\n",__LINE__,#c); exit(1); } } while (0)
static unsigned runs, drops;
static XrtTaskResult scalar(const int64_t *args,uint32_t count) {
    CHECK(count==1);
    ++runs;
    return (XrtTaskResult){.value=args[0]};
}
static XrtTaskResult error(const int64_t *args,uint32_t count) {
    CHECK(!count);
    (void)args;
    return (XrtTaskResult){.kind=XRT_TASK_ERROR,.value=456,.source_id=1};
}
static XrtTaskResult fail(const int64_t *args,uint32_t count) {
    CHECK(!count);
    (void)args;
    xrt_arithmetic_panic(420,1);
}
typedef struct Frame {
    XrtTaskId child;
} Frame;
static void release_frame(void *owned) {
    Frame *f=owned;
    xrt_native_task_release(f->child,1);
    xrt_native_task_frame_free(f);
    ++drops;
}
static XrtTaskStep resumed(void *frame,XrtTaskResult dep) {
    CHECK(((Frame *)frame)->child);
    xrt_native_task_check_result(dep,1);
    return (XrtTaskStep){.result={.value=dep.value+1}};
}
static XrtTaskStep chain(const int64_t *args,uint32_t count) {
    CHECK(count==1 && args[0]>=0);
    if (!args[0]) return (XrtTaskStep){.result={.value=17}};
    int64_t child_argument=args[0]-1;
    XrtTaskId child=xrt_native_task_spawn_step(chain,&child_argument,1,1);
    XrtTaskResult ignored={.value=99};
    CHECK(!xrt_native_task_try_ready(child,&ignored,1) && ignored.value==99);
    Frame *frame=xrt_native_task_frame_allocate(sizeof(*frame),1);
    CHECK(!frame->child);
    frame->child=child;
    return (XrtTaskStep){.wait_for=child,.resume=resumed,.frame=frame,.drop_frame=release_frame};
}

static void basic(void *context) {
    (void)context;
    XrtSingleScheduler *s=xrt_execution_tasks();
    CHECK(s && !s->live && !s->billing);
    int64_t arg=42;
    XrtTaskId first=xrt_native_task_spawn(scalar,&arg,1,1);
    xrt_native_task_retain(first,1);
    arg=7;
    XrtTaskId second=xrt_native_task_spawn(scalar,&arg,1,1);
    arg=0;
    XrtTaskResult r={.value=-1};
    CHECK(!xrt_native_task_try_ready(first,&r,1) && runs==0 && r.value==-1);
    CHECK(xrt_native_task_await(second,1).value==7 && runs==2);
    CHECK(xrt_native_task_try_ready(first,&r,1) && r.value==42);
    xrt_native_task_release(first,1);
    CHECK(xrt_native_task_await(first,1).value==42 && runs==2);
    xrt_native_task_release(first,1);
    xrt_native_task_release(second,1);
    CHECK(s->live==0 && !s->suspensions && !s->frames);
    CHECK(xrt_single_release(s,second)==XRT_MANAGED_ARGUMENT);
    XrtTaskId failed=xrt_native_task_spawn(error,NULL,0,1);
    for (unsigned i=0;i<2;++i) {
        r=xrt_native_task_await(failed,1);
        CHECK(r.kind==XRT_TASK_ERROR && r.value==456 && r.source_id==1);
    }
    xrt_native_task_release(failed,1);
    int64_t depth=4096;
    XrtTaskId root=xrt_native_task_spawn_step(chain,&depth,1,1);
    r=xrt_native_task_await(root,1);
    CHECK(r.kind==XRT_TASK_VALUE && r.value==depth+17 && drops==(unsigned)depth);
    CHECK(s->suspensions==(uint64_t)depth && !s->frames);
    CHECK(xrt_native_task_await(root,1).value==depth+17 && s->suspensions==(uint64_t)depth);
    xrt_native_task_release(root,1);
    depth=5;
    CHECK(xrt_native_task_drive_step(chain(&depth,1),1).value==22);
    CHECK(!s->live && !s->frames);
    /* A queued task keeps running when its last external owner goes away. */
    XrtTaskId detached=xrt_native_task_spawn(scalar,&arg,1,1);
    xrt_native_task_release(detached,1);
    CHECK(s->live==1 && runs==2);
}
static void panic_task(void *context) {
    (void)context;
    XrtSingleScheduler *s=xrt_execution_tasks();
    XrtTaskId id=xrt_native_task_spawn(fail,NULL,0,1);
    XrtTaskResult result={0};
    CHECK(xrt_single_await(s,id,&result)==XRT_MANAGED_OK);
    CHECK(result.kind==XRT_TASK_PANIC && result.value==420 && result.source_id==1);
    CHECK(result.failure && result.failure->kind==XRT_FAILURE_TYPED_PANIC);
    CHECK(xrt_native_task_await(id,1).value==0);
    CHECK(0);
}
typedef struct SharedWait {
    XrtTaskId child;
    uint32_t visits;
} SharedWait;
static XrtTaskStep waiter(void *context,uint32_t worker_id,const int64_t *args,uint32_t count) {
    (void)args;
    CHECK(count==0 && worker_id==7);
    SharedWait *shared=context;
    XrtTaskResult result={0};
    /* A worker can poll; a synchronous nested drive is rejected even when
     * the callee presents a real task ID. */
    CHECK(xrt_single_await(xrt_execution_tasks(),shared->child,&result)==XRT_MANAGED_ARGUMENT);
    Frame *f=xrt_native_task_frame_allocate(sizeof(*f),1);
    f->child=shared->child;
    xrt_native_task_retain(f->child,1);
    ++shared->visits;
    return (XrtTaskStep){.wait_for=f->child,.resume=resumed,.frame=f,.drop_frame=release_frame};
}
static void fanout(void *context) {
    (void)context;
    XrtSingleScheduler *s=xrt_execution_tasks();
    SharedWait shared={0};
    XrtTaskId a=0,b=0;
    CHECK(xrt_single_spawn(s,waiter,&shared,7,NULL,0,&a)==XRT_MANAGED_OK);
    CHECK(xrt_single_spawn(s,waiter,&shared,7,NULL,0,&b)==XRT_MANAGED_OK);
    int64_t value=28;
    shared.child=xrt_native_task_spawn(scalar,&value,1,1);
    CHECK(xrt_native_task_await(b,1).value==29);
    CHECK(xrt_native_task_await(a,1).value==29 && shared.visits==2);
    CHECK(s->suspensions==2 && !s->frames);
    xrt_native_task_release(a,1);
    xrt_native_task_release(b,1);
    xrt_native_task_release(shared.child,1);
    CHECK(!s->live);
}
static XrtTaskStep resolver(void *context,uint32_t worker_id,const int64_t *args,uint32_t count) {
    (void)worker_id;
    (void)args;
    CHECK(count==0);
    SharedWait *shared=context;
    XrtSingleScheduler *s=xrt_execution_tasks();
    CHECK(shared->visits==2 && s->suspensions==2);
    CHECK(xrt_single_resolve(s,shared->child,(XrtTaskResult){.value=30})==XRT_MANAGED_OK);
    CHECK(xrt_single_resolve(s,shared->child,(XrtTaskResult){.value=10})==XRT_MANAGED_ARGUMENT);
    return (XrtTaskStep){0};
}
static XrtTaskStep observed_cancel(void *unused,XrtTaskResult dep) {
    (void)unused;
    CHECK(dep.kind==XRT_TASK_CANCELLED);
    return (XrtTaskStep){.result={.value=91}};
}
static XrtTaskStep wait_or_abandon(void *context,uint32_t worker_id,const int64_t *args,uint32_t count) {
    (void)args;
    CHECK(count==0);
    XrtTaskId id=*(XrtTaskId *)context;
    if (worker_id==1) return (XrtTaskStep){.wait_for=id,.resume=observed_cancel};
    CHECK(xrt_single_release(xrt_execution_tasks(),id)==XRT_MANAGED_OK);
    return (XrtTaskStep){0};
}
static void promise_fanout(void *context) {
    (void)context;
    SharedWait shared={0};
    XrtTaskId first=0,second=0,signal=0;
    XrtSingleScheduler *s=xrt_execution_tasks();
    CHECK(xrt_single_promise(s,&shared.child)==XRT_MANAGED_OK && !s->first);
    CHECK(xrt_single_spawn(s,waiter,&shared,7,NULL,0,&first)==XRT_MANAGED_OK);
    CHECK(xrt_single_spawn(s,waiter,&shared,7,NULL,0,&second)==XRT_MANAGED_OK);
    CHECK(xrt_single_spawn(s,resolver,&shared,9,NULL,0,&signal)==XRT_MANAGED_OK);
    CHECK(xrt_native_task_await(second,1).value==31 && xrt_native_task_await(first,1).value==31);
    CHECK(xrt_native_task_await(shared.child,1).value==30);
    xrt_native_task_release(shared.child,1);
    xrt_native_task_release(first,1);
    xrt_native_task_release(second,1);
    xrt_native_task_release(signal,1);
    CHECK(!s->live && !s->frames);
    /* Reuse charges the same budget as a fresh event and cannot resurrect
     * an old id, even when the new record occupies the same allocation. */
    XrtBillingStats idle = xrt_billing_owner_stats(s->billing);
    XrtTaskId next = 0;
    xrt_billing_owner_fail_after(s->billing,0);
    CHECK(xrt_single_promise(s,&next)==XRT_MANAGED_OOM && !next && !s->live);
    xrt_billing_owner_fail_after(s->billing,SIZE_MAX);
    CHECK(xrt_single_promise(s,&next)==XRT_MANAGED_OK && next!=shared.child);
    CHECK(xrt_single_resolve(s,shared.child,(XrtTaskResult){0})==XRT_MANAGED_ARGUMENT);
    CHECK(xrt_single_resolve(s,next,(XrtTaskResult){.value=42})==XRT_MANAGED_OK);
    CHECK(xrt_native_task_await(next,1).value==42);
    xrt_native_task_release(next,1);
    XrtBillingStats after = xrt_billing_owner_stats(s->billing);
    CHECK(after.blocks==idle.blocks && after.bytes==idle.bytes && after.allocations==idle.allocations+1);
    XrtTaskId abandoned=0;
    CHECK(xrt_single_promise(s,&abandoned)==XRT_MANAGED_OK);
    first=second=0;
    CHECK(xrt_single_spawn(s,wait_or_abandon,&abandoned,1,NULL,0,&first)==XRT_MANAGED_OK);
    CHECK(xrt_single_spawn(s,wait_or_abandon,&abandoned,2,NULL,0,&second)==XRT_MANAGED_OK);
    CHECK(xrt_native_task_await(first,1).value==91);
    xrt_native_task_release(first,1);
    xrt_native_task_release(second,1);
    CHECK(!s->live);
    CHECK(xrt_single_resolve(s,abandoned,(XrtTaskResult){0})==XRT_MANAGED_ARGUMENT);
}
static XrtTaskResult cancelled(const int64_t *args,uint32_t count) {
    (void)args;
    CHECK(!count);
    return (XrtTaskResult){.kind=XRT_TASK_CANCELLED,.source_id=1};
}
static void cancel_task(void *context) {
    (void)context;
    XrtTaskId id=xrt_native_task_spawn(cancelled,NULL,0,1);
    XrtTaskResult result={0};
    CHECK(xrt_single_await(xrt_execution_tasks(),id,&result)==XRT_MANAGED_OK);
    CHECK(result.kind==XRT_TASK_CANCELLED && result.source_id==1);
    (void)xrt_native_task_await(id,1);
    CHECK(0);
}
#include "single_task_array_cases.h"
static XrtTaskResult complete_string(const int64_t *args, uint32_t count) {
    (void)args; CHECK(!count);
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    XrtManagedHeader *owned = NULL;
    CHECK(xrt_managed_frame_enter(root, 1, &frame) == XRT_MANAGED_OK);
    xrt_native_string_create(frame, 0, "done", 4, 1);
    CHECK(xrt_managed_slot_take(frame, 0, &owned) == XRT_MANAGED_OK);
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
    return (XrtTaskResult){.kind=XRT_TASK_STRING, .string=owned};
}
static void array_result_promise(void *context) {
    XrtSingleScheduler *scheduler = xrt_execution_tasks();
    scheduler->requested_workers = context ? 2 : 1;
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root, 3, &frame) == XRT_MANAGED_OK);
    int64_t input[] = {17, 31};
    xrt_native_array_create(frame, 0, &(XrtArrayInput){XRT_BACKING_ARRAY_I64, input, 2}, 1);
    XrtTaskResult result = {.kind=XRT_TASK_ARRAY_I64};
    CHECK(xrt_managed_slot_take(frame, 0, &result.managed) == XRT_MANAGED_OK);
    XrtTaskId promise = 0;
    CHECK(xrt_single_promise(scheduler, &promise) == XRT_MANAGED_OK);
    CHECK(xrt_single_resolve(scheduler, promise, result) == XRT_MANAGED_OK);
    xrt_managed_drop(result.managed);
    XrtTaskResult observed = xrt_native_task_await(promise, 1);
    xrt_native_task_copy_managed(observed, XRT_TASK_ARRAY_I64, frame, 1, 1);
    CHECK(xrt_native_task_try_ready(promise, &observed, 1));
    xrt_native_task_copy_managed(observed, XRT_TASK_ARRAY_I64, frame, 2, 1);
    xrt_native_task_release(promise, 1);
    CHECK(xr_signed_rc_read(&observed.managed->references) == (context ? -2 : 2));
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
    CHECK(!scheduler->live);
}
static XrtTaskResult all_publication_value(const int64_t *arguments, uint32_t count) {
    CHECK(count == 1);
    return (XrtTaskResult){.value=arguments[0]};
}
static void all_result_publication(void *context) {
    (void)context;
    XrtSingleScheduler *scheduler = xrt_execution_tasks();
    scheduler->requested_workers = 2;
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root,1,&frame) == XRT_MANAGED_OK);
    int64_t input[] = {17,31};
    XrtTaskId tasks[] = {xrt_native_task_spawn_scalar(all_publication_value,input,1,1),
        xrt_native_task_spawn_scalar(all_publication_value,input+1,1,1)};
    xrt_native_task_array_create(frame,0,XRT_VALUE_ARRAY_TASK_I64,tasks,2,1);
    XrtManagedHeader *inputs = NULL;
    CHECK(xrt_managed_slot_borrow(frame,0,&inputs) == XRT_MANAGED_OK);
    XrtTaskId all = 0;
    CHECK(xrt_native_task_all_i64_checked(inputs,1,&all) == XRT_MANAGED_OK);
    XrtTaskResult result = xrt_native_task_await(all,1);
    CHECK(result.kind == XRT_TASK_ARRAY_I64 && xr_signed_rc_read(&result.managed->references) == -1);
    xrt_native_task_release(all,1);
    for (size_t i = 0; i < 2; ++i) xrt_native_task_release(tasks[i],1);
    CHECK(xrt_managed_frame_leave(root,frame) == XRT_MANAGED_OK && !scheduler->live);
}
static void string_task_array_owners(void *context) {
    (void)context;
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root,3,&frame) == XRT_MANAGED_OK);
    XrtTaskId id = xrt_native_task_spawn(complete_string,NULL,0,1);
    XrtTaskId ids[] = {id,0};
    CHECK(xrt_native_task_array_create_checked(frame,0,XRT_VALUE_ARRAY_TASK_STRING,ids,2) == XRT_MANAGED_ARGUMENT);
    ids[1] = id;
    xrt_native_task_array_create(frame,0,XRT_VALUE_ARRAY_TASK_STRING,ids,2,1);
    xrt_native_task_array_create(frame,1,XRT_VALUE_ARRAY_TASK_I64,NULL,0,1);
    xrt_native_task_array_create(frame,2,XRT_VALUE_ARRAY_TASK_UNIT,NULL,0,1);
    const XrtValueKind kinds[] = {XRT_VALUE_ARRAY_TASK_STRING, XRT_VALUE_ARRAY_TASK_I64, XRT_VALUE_ARRAY_TASK_UNIT};
    XrtManagedHeader *rows[3] = {0};
    for (size_t i = 0; i < 3; ++i) {
        CHECK(xrt_managed_slot_borrow(frame,i,&rows[i]) == XRT_MANAGED_OK);
        for (size_t j = 0; j < 3; ++j) CHECK(xrt_task_array_matches(rows[i],kinds[j]) == (i == j));
    }
    xrt_native_task_release(id,1);
    XrtTaskId first = xrt_native_task_array_get(rows[0],0,1), second = xrt_native_task_array_get(rows[0],1,1);
    CHECK(first == second && first == id);
    CHECK(xrt_managed_frame_leave(root,frame) == XRT_MANAGED_OK);
    XrtTaskResult a = xrt_native_task_await(first,1), b = xrt_native_task_await(second,1);
    CHECK(a.kind == XRT_TASK_STRING && b.kind == XRT_TASK_STRING && a.string && a.string == b.string);
    CHECK(xrt_managed_retain(a.string));
    xrt_native_task_release(first,1);
    xrt_native_task_release(second,1);
    CHECK(xrt_execution_tasks()->live == 0 && atomic_load_explicit(&a.string->references,memory_order_relaxed) == 1);
    xrt_managed_drop(a.string);
}
typedef struct StringObserver {
    XrtTaskId *producer;
    XrtManagedHeader *copy;
} StringObserver;
static void observer_frame_drop(void *borrowed) { (void)borrowed; }
static XrtTaskStep observe_string(void *frame, XrtTaskResult ready) {
    StringObserver *observer = frame;
    CHECK(!observer->copy && ready.kind == XRT_TASK_STRING && xrt_managed_retain(ready.string));
    observer->copy = ready.string;
    return (XrtTaskStep){0};
}
static XrtTaskStep wait_for_string(void *context, uint32_t worker, const int64_t *args, uint32_t count) {
    (void)worker; (void)args; CHECK(!count);
    StringObserver *observer = context;
    return (XrtTaskStep){.wait_for=*observer->producer, .frame=observer,
        .resume=observe_string, .drop_frame=observer_frame_drop};
}
static void string_observations(void *context) {
    (void)context;
    XrtTaskId task = 0, a = 0, b = 0;
    StringObserver first_waiter = {.producer=&task}, second_waiter = {.producer=&task};
    XrtSingleScheduler *scheduler = xrt_execution_tasks();
    CHECK(xrt_single_spawn(scheduler, wait_for_string, &first_waiter, 0, NULL, 0, &a) == XRT_MANAGED_OK);
    CHECK(xrt_single_spawn(scheduler, wait_for_string, &second_waiter, 0, NULL, 0, &b) == XRT_MANAGED_OK);
    task = xrt_native_task_spawn(complete_string, NULL, 0, 1);
    XrtTaskResult first = xrt_native_task_await(task, 1), second = {0};
    CHECK(first.kind == XRT_TASK_STRING && first.string && xrt_managed_retain(first.string));
    CHECK(xrt_native_task_try_ready(task, &second, 1) && second.kind == XRT_TASK_STRING);
    CHECK(second.string == first.string);
    CHECK(xrt_native_task_await(a, 1).kind == XRT_TASK_VALUE);
    CHECK(xrt_native_task_await(b, 1).kind == XRT_TASK_VALUE);
    xrt_native_task_release(a, 1);
    xrt_native_task_release(b, 1);
    xrt_native_task_release(task, 1);
    CHECK(first_waiter.copy == first.string && second_waiter.copy == first.string);
    CHECK(atomic_load_explicit(&first.string->references, memory_order_relaxed) == 3);
    xrt_managed_drop(first_waiter.copy);
    xrt_managed_drop(second_waiter.copy);
    CHECK(atomic_load_explicit(&first.string->references, memory_order_relaxed) == 1);
    xrt_managed_drop(first.string);
}


static XrtTaskResult fail_with_message(const int64_t *args, uint32_t count) {
    XrtTaskResult text = complete_string(args, count);
    xrt_message_panic_take(&text.string, 445, 1);
}
static void observe_failure(void *context) {
    XrtManagedHeader **saved = context;
    XrtSingleScheduler *scheduler = xrt_execution_tasks();
    XrtTaskId task = xrt_native_task_spawn(fail_with_message, NULL, 0, 1);
    XrtTaskResult outcome = {0};
    bool ready = true;
    CHECK(xrt_single_poll(scheduler, task, &ready, &outcome) == XRT_MANAGED_OK && !ready);
    CHECK(xrt_single_await(scheduler, task, &outcome) == XRT_MANAGED_OK && outcome.kind == XRT_TASK_PANIC);
    CHECK(xrt_task_failure_snapshot(scheduler, outcome, &saved[0]) == XRT_MANAGED_OK);
    CHECK(xrt_single_poll(scheduler, task, &ready, &outcome) == XRT_MANAGED_OK && ready);
    CHECK(xrt_task_failure_snapshot(scheduler, outcome, &saved[1]) == XRT_MANAGED_OK);
    xrt_native_task_release(task, 1);
}
static void inspect_failure_after_shutdown(XrtManagedHeader **saved) {
    const XrtTaskResult *first = xrt_task_failure_snapshot_borrow(saved[0]);
    const XrtTaskResult *second = xrt_task_failure_snapshot_borrow(saved[1]);
    CHECK(first && second && first->failure != second->failure && first->value == 445 && second->source_id == 1);
    CHECK(first->failure->kind == XRT_FAILURE_MESSAGE_PANIC && second->failure->kind == XRT_FAILURE_MESSAGE_PANIC);
    XrtManagedHeader *message = first->failure->detail.message.message;
    CHECK(message == second->failure->detail.message.message && !xrt_task_failure_snapshot_borrow(message));
    CHECK(xr_signed_rc_read(&message->references) == 2);
    xrt_managed_drop(saved[0]);
    CHECK(xr_signed_rc_read(&message->references) == 1);
    xrt_managed_drop(saved[1]);
}
static void detached_failure(void *context) {
    const char *mode=context;
    if (strcmp(mode,"array")==0) { task_array_unobserved(); return; }
    XrtTaskId id=xrt_native_task_spawn(strcmp(mode,"warn")==0 ? error : fail,NULL,0,1);
    if (strcmp(mode,"retained")!=0) xrt_native_task_release(id,1);
}

typedef struct OwnedArgument {
    unsigned started, released;
    bool panic;
} OwnedArgument;

static void drop_argument(void *context) {
    OwnedArgument *argument=context;
    CHECK(argument->released++==0);
}
static XrtTaskStep start_argument(void *context) {
    OwnedArgument *argument=context;
    CHECK(!argument->released && argument->started++==0);
    if (argument->panic) xrt_arithmetic_panic(420,1);
    return (XrtTaskStep){.result={.value=27}};
}
static void submit_argument(void *context) {
    OwnedArgument *argument=context;
    XrtTaskId task=xrt_native_task_spawn_owned(start_argument,argument,drop_argument,1);
    CHECK(!argument->started && !argument->released);
    XrtTaskResult result={0};
    CHECK(xrt_single_await(xrt_execution_tasks(),task,&result)==XRT_MANAGED_OK);
    CHECK(result.kind==(argument->panic ? XRT_TASK_PANIC : XRT_TASK_VALUE));
    CHECK(result.value==(argument->panic ? 420 : 27));
    CHECK(argument->started==1 && argument->released==1);
    xrt_native_task_release(task,1);
}
static void discard_queue(void *context) {
    XrtSingleScheduler queue={.values=xrt_execution_tasks()->values};
    XrtTaskId task=0;
    CHECK(xrt_single_spawn_owned(&queue,start_argument,context,drop_argument,0,1,&task)==XRT_MANAGED_OK);
    xrt_single_dispose(&queue);
}

#include "single_scalar_worker_cases.h"
#include "single_blocking_cases.h"
#include "single_atomic_worker_cases.h"
#include "single_task_call_cases.h"
#include "single_task_scope_cases.h"

static void deny_alloc(void *context) {
    (void)context;
    int64_t arg=0;
    (void)xrt_native_task_spawn(scalar,&arg,1,1);
    CHECK(0);
}
#include "single_task_first_cases.h"
#include "single_task_all_cases.h"

typedef struct MainTaskProbe {
    uint64_t owner;
    XrtTaskId ordinary;
    unsigned visits;
} MainTaskProbe;

static XrtTaskStep unexpected_main_task(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)context; (void)role; (void)args; (void)count;
    CHECK(false);
    return (XrtTaskStep){0};
}

static XrtTaskStep main_probe_background(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    MainTaskProbe *probe = context;
    CHECK(!count && !xrt_native_task_is_main() && xr_thread_current_id() != probe->owner && probe->visits == 1);
    XrtTaskId rejected = 0;
    CHECK(xrt_single_spawn_main_at(xrt_execution_tasks(),unexpected_main_task,NULL,0,NULL,0,1,&rejected) ==
        XRT_MANAGED_ARGUMENT && !rejected);
    ++probe->visits;
    return (XrtTaskStep){.result.value=41};
}

static void keep_main_probe(void *unused) { (void)unused; }

typedef struct OrdinaryDriveProbe {
    XrtSleepWait sleep;
    uint64_t entry, started, resumed;
    XrtManagedRoot *root;
} OrdinaryDriveProbe;

static XrtTaskStep ordinary_drive_resume(void *context, XrtTaskResult result) {
    OrdinaryDriveProbe *probe = context;
    probe->resumed = xr_thread_current_id();
    CHECK(probe->resumed != probe->entry && !xrt_native_task_is_main());
    CHECK(result.kind == XRT_TASK_VALUE && !xrt_managed_frame_boundary(probe->root));
    xrt_native_sleep_finish(&probe->sleep,1);
    CHECK(!atomic_load(&scalar_returned));
    atomic_store(&scalar_continue,true);
    return (XrtTaskStep){.result.value=42};
}

static XrtTaskStep ordinary_drive_start(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    OrdinaryDriveProbe *probe = context;
    probe->started = xr_thread_current_id();
    CHECK(!count && probe->started != probe->entry && !xrt_native_task_is_main());
    CHECK(!xrt_managed_frame_boundary(probe->root));
    int64_t expected = 17;
    CHECK(scalar_observe_start(&expected,1).value == expected);
    xrt_native_sleep_begin(2,&probe->sleep,1);
    return (XrtTaskStep){.wait_for=probe->sleep.ready,.resume=ordinary_drive_resume,
        .frame=probe,.drop_frame=keep_main_probe};
}

static void ordinary_worker_resume(void *unused) {
    (void)unused;
    XrtSingleScheduler *s = xrt_execution_tasks();
    s->requested_workers = 2;
    OrdinaryDriveProbe probe = {.entry=xr_thread_current_id(),.root=xrt_native_managed_root(1)};
    XrtManagedFrame *entry = NULL;
    CHECK(xrt_managed_frame_enter(probe.root,1,&entry) == XRT_MANAGED_OK);
    xrt_native_string_create(entry,0,"entry",5,1);
    XrtManagedHeader *owned = NULL;
    CHECK(xrt_managed_slot_borrow(entry,0,&owned) == XRT_MANAGED_OK && owned);
    atomic_store(&scalar_started,false);
    atomic_store(&scalar_continue,false);
    atomic_store(&scalar_returned,false);
    int64_t expected = 17;
    XrtTaskId scalar = xrt_native_task_spawn_scalar(scalar_hold,&expected,1,1);
    XrtTaskId id = 0;
    CHECK(xrt_single_spawn(s,ordinary_drive_start,&probe,0,NULL,0,&id) == XRT_MANAGED_OK);
    CHECK(xrt_native_task_await(id,1).value == 42 && s->suspensions == 1);
    CHECK(probe.started && probe.resumed && xr_thread_current_id() == probe.entry && xrt_native_task_is_main());
    CHECK(xrt_managed_frame_boundary(probe.root) == entry);
    XrtManagedHeader *kept = NULL;
    CHECK(xrt_managed_slot_borrow(entry,0,&kept) == XRT_MANAGED_OK && kept == owned);
    CHECK(xrt_native_task_await(scalar,1).value == expected && atomic_load(&scalar_returned));
    xrt_native_task_release(scalar,1);
    xrt_native_task_release(id,1);
    CHECK(!s->live && !s->frames);
    CHECK(xrt_managed_frame_leave(probe.root,entry) == XRT_MANAGED_OK);
}

typedef struct TimerHandoffProbe {
    XrtSleepWait sleep;
    XrtManagedRoot *root, *worker_root;
    XrtManagedFrame *parked;
    XrtManagedHeader *owned;
    uint64_t entry, started, resumed;
    bool deny_peer;
} TimerHandoffProbe;

static XrtTaskStep timer_handoff_resume(void *context, XrtTaskResult result) {
    TimerHandoffProbe *probe = context;
    probe->resumed = xr_thread_current_id();
    CHECK(!xrt_native_task_is_main() && !xrt_managed_frame_boundary(probe->root));
    CHECK(result.kind == XRT_TASK_VALUE);
    CHECK(xrt_native_managed_root(1) == probe->worker_root && !xrt_managed_frame_boundary(probe->worker_root));
    XrtManagedFrameLocations homes = {0};
    CHECK(xrt_managed_frame_resume(probe->worker_root,&probe->parked,&homes) == XRT_MANAGED_OK);
    XrtManagedHeader *owned = NULL;
    CHECK(xrt_managed_slot_borrow(homes.frame,0,&owned) == XRT_MANAGED_OK && owned == probe->owned);
    probe->owned = NULL;
    CHECK(xrt_managed_frame_leave(probe->worker_root,homes.frame) == XRT_MANAGED_OK);
    xrt_native_sleep_finish(&probe->sleep,1);
    return (XrtTaskStep){.result.value=42};
}

static XrtTaskStep timer_handoff_start(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    TimerHandoffProbe *probe = context;
    probe->started = xr_thread_current_id();
    CHECK(!count && !xrt_native_task_is_main() && !xrt_managed_frame_boundary(probe->root));
    probe->worker_root = xrt_native_managed_root(1);
    CHECK(probe->worker_root != probe->root);
    XrtManagedFrame *live = NULL;
    CHECK(xrt_managed_frame_enter(probe->worker_root,1,&live) == XRT_MANAGED_OK);
    xrt_native_string_create(live,0,"worker",6,1);
    CHECK(xrt_managed_slot_borrow(live,0,&probe->owned) == XRT_MANAGED_OK && probe->owned);
    XrtSingleScheduler *s = xrt_execution_tasks();
    XrtSingleTask *task = xrt_task_current(s);
    CHECK(task && xrt_task_dispatch_worker(s) == probe->started);
    XrtBlockingCall raw = {0};
    xrt_blocking_enter(&raw);
    CHECK(raw.strand.root == probe->worker_root && !xrt_managed_frame_boundary(probe->worker_root));
    CHECK(!xrt_task_current(s) && !xrt_task_dispatch_worker(s));
    xrt_blocking_leave(&raw);
    CHECK(xrt_task_current(s) == task && xrt_task_dispatch_worker(s) == probe->started);
    CHECK(xrt_managed_frame_boundary(probe->worker_root) == live);
    CHECK(xrt_managed_frame_park(probe->worker_root,live,&probe->parked) == XRT_MANAGED_OK);
    xrt_native_sleep_begin(100,&probe->sleep,1);
    if (probe->deny_peer) xrt_billing_owner_fail_after(xrt_execution_tasks()->billing,0);
    return (XrtTaskStep){.wait_for=probe->sleep.ready,.resume=timer_handoff_resume,
        .frame=probe,.drop_frame=keep_main_probe};
}

static void ordinary_worker_timer_handoff(void *context) {
    XrtSingleScheduler *s = xrt_execution_tasks();
    s->requested_workers = 2;
    TimerHandoffProbe probe = {.entry=xr_thread_current_id(),.root=xrt_native_managed_root(1),
        .deny_peer=context && *(const bool *)context};
    XrtManagedFrame *entry = NULL;
    CHECK(xrt_managed_frame_enter(probe.root,1,&entry) == XRT_MANAGED_OK);
    xrt_native_string_create(entry,0,"entry",5,1);
    XrtManagedHeader *kept = NULL;
    CHECK(xrt_managed_slot_borrow(entry,0,&kept) == XRT_MANAGED_OK && kept);
    const unsigned tasks = probe.deny_peer ? 1 : 2;
    for (unsigned n=0; n<tasks; ++n) {
        XrtTaskId task = 0;
        CHECK(xrt_single_spawn(s,timer_handoff_start,&probe,0,NULL,0,&task) == XRT_MANAGED_OK);
        CHECK(xrt_native_task_await(task,1).value == 42 && s->suspensions == n+1);
        CHECK(!probe.parked);
        CHECK(probe.started && probe.resumed && (probe.started == probe.resumed) == probe.deny_peer);
        if (probe.deny_peer) xrt_billing_owner_fail_after(s->billing,SIZE_MAX);
        CHECK(probe.started != probe.entry && probe.resumed != probe.entry);
        CHECK(xr_thread_current_id() == probe.entry && xrt_managed_frame_boundary(probe.root) == entry);
        XrtManagedHeader *after = NULL;
        CHECK(xrt_managed_slot_borrow(entry,0,&after) == XRT_MANAGED_OK && after == kept);
        xrt_native_task_release(task,1);
    }
    CHECK(!s->live && !s->frames && !xrt_single_timer_pending(s));
    CHECK(xrt_managed_frame_leave(probe.root,entry) == XRT_MANAGED_OK);
}

typedef struct FrameRootFailureProbe {
    XrtManagedRoot *entry;
    bool deny, entered;
} FrameRootFailureProbe;

static XrtTaskStep worker_frame_failure(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    FrameRootFailureProbe *probe = context;
    CHECK(!count && !xrt_native_task_is_main());
    if (probe->deny) xrt_billing_owner_fail_after(xrt_execution_tasks()->billing,0);
    XrtManagedRoot *root = xrt_native_managed_root(1);
    CHECK(root != probe->entry && !probe->deny);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root,1,&frame) == XRT_MANAGED_OK);
    xrt_native_string_create(frame,0,"failed task",11,1);
    probe->entered = true;
    xrt_arithmetic_panic(420,1);
}

static void ordinary_frame_root_failure(void *context) {
    XrtSingleScheduler *s = xrt_execution_tasks();
    s->requested_workers = 2;
    FrameRootFailureProbe probe = {.entry=xrt_native_managed_root(1),.deny=context && *(const bool *)context};
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(probe.entry,1,&frame) == XRT_MANAGED_OK);
    xrt_native_string_create(frame,0,"entry",5,1);
    XrtManagedHeader *before = NULL;
    CHECK(xrt_managed_slot_borrow(frame,0,&before) == XRT_MANAGED_OK && before);
    XrtTaskId task = 0;
    CHECK(xrt_single_spawn(s,worker_frame_failure,&probe,0,NULL,0,&task) == XRT_MANAGED_OK);
    XrtTaskResult result = {0};
    CHECK(xrt_single_await(s,task,&result) == XRT_MANAGED_OK && result.kind == XRT_TASK_PANIC && result.failure);
    CHECK(xrt_native_managed_root(1) == probe.entry && xrt_managed_frame_boundary(probe.entry) == frame);
    CHECK(probe.entered != probe.deny);
    if (probe.deny) {
        CHECK(result.failure->kind == XRT_FAILURE_VALUE && result.failure->detail.value.status == XR_XIR_VALUE_OOM);
        xrt_billing_owner_fail_after(s->billing,SIZE_MAX);
    } else CHECK(result.failure->kind == XRT_FAILURE_TYPED_PANIC && result.value == 420);
    XrtManagedHeader *after = NULL;
    CHECK(xrt_managed_slot_borrow(frame,0,&after) == XRT_MANAGED_OK && before == after);
    xrt_native_task_release(task,1);
    CHECK(!s->live && !s->frames);
    CHECK(xrt_managed_frame_leave(probe.entry,frame) == XRT_MANAGED_OK);
}

typedef struct ParallelFrameProbe {
    XrtValueRoot *values;
    xr_mutex_t lock;
    xr_cond_t changed;
    unsigned live;
    bool release;
    XrtManagedRoot *roots[2];
    uint64_t threads[2];
} ParallelFrameProbe;

typedef struct ParallelFrameCall {
    ParallelFrameProbe *probe;
    unsigned lane;
} ParallelFrameCall;

static void *parallel_frame_body(void *context) {
    ParallelFrameCall *call = context;
    ParallelFrameProbe *probe = call->probe;
    XrtManagedRoot *owned = NULL, *root = NULL;
    XrtValueBinding previous = xrt_value_root_bind((XrtValueBinding){.root=probe->values,.sources=1,.frames=&owned});
    CHECK(xrt_native_managed_root_checked(&root) == XRT_MANAGED_OK && root && root == owned);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root,2,&frame) == XRT_MANAGED_OK);
    xrt_native_string_create(frame,0,"first",5,1);
    xr_mutex_lock(&probe->lock);
    probe->roots[call->lane] = root;
    probe->threads[call->lane] = xr_thread_current_id();
    ++probe->live;
    xr_cond_broadcast(&probe->changed);
    while (!probe->release) CHECK(xr_cond_wait_for_ns(&probe->changed,&probe->lock,UINT64_C(5000000000)));
    xr_mutex_unlock(&probe->lock);
    xrt_native_string_create(frame,1,"second",6,1);
    CHECK(xrt_native_managed_root(1) == root && xrt_managed_frame_boundary(root) == frame);
    CHECK(xrt_managed_frame_leave(root,frame) == XRT_MANAGED_OK);
    (void)xrt_value_root_bind(previous);
    CHECK(xrt_managed_root_destroy(&owned) == XRT_MANAGED_OK);
    return NULL;
}

static void parallel_frame_roots(void *unused) {
    (void)unused;
    XrtValueRoot *values = xrt_value_root_active();
    XrtManagedRoot *entry = xrt_native_managed_root(1);
    const XrtBackingTypes *backings = NULL;
    CHECK(xrt_native_values_backings(values,&backings) == XRT_MANAGED_OK && backings);
    XrtBillingOwner *billing = NULL;
    CHECK(xrt_native_values_prepare(values,&billing) == XRT_MANAGED_OK && billing);
    XrtBillingStats before = xrt_billing_owner_stats(billing);
    ParallelFrameProbe probe = {.values=values};
    xr_mutex_init(&probe.lock);
    xr_cond_init(&probe.changed);
    ParallelFrameCall calls[] = {{&probe,0},{&probe,1}};
    xr_thread_t threads[2] = {0};
    for (unsigned i=0; i<2; ++i) CHECK(xr_thread_create(&threads[i],parallel_frame_body,&calls[i]));
    xr_mutex_lock(&probe.lock);
    while (probe.live != 2) CHECK(xr_cond_wait_for_ns(&probe.changed,&probe.lock,UINT64_C(5000000000)));
    CHECK(probe.threads[0] != probe.threads[1]);
    CHECK(probe.roots[0] != probe.roots[1] && probe.roots[0] != entry && probe.roots[1] != entry);
    CHECK(xrt_native_managed_root(1) == entry && !xrt_managed_frame_boundary(entry));
    probe.release = true;
    xr_cond_broadcast(&probe.changed);
    xr_mutex_unlock(&probe.lock);
    for (unsigned i=0; i<2; ++i) CHECK(xr_thread_join(threads[i],NULL) == 0);
    xr_cond_destroy(&probe.changed);
    xr_mutex_destroy(&probe.lock);
    XrtBillingStats after = xrt_billing_owner_stats(billing);
    CHECK(after.bytes == before.bytes && after.blocks == before.blocks);
}

typedef struct PeerChannelProbe {
    XrtManagedHeader *sender, *receiver;
    XrtTaskId receive_task;
    XrtSinglePark original_park;
    XrtChannelI64Wait receive;
    XrtSleepWait sleep;
    uint64_t parked_worker, sending_worker, resumed_worker;
    unsigned resumes;
    bool cancel_ready;
} PeerChannelProbe;

static XrtTaskStep peer_channel_receive_resume(void *context, XrtTaskResult dependency) {
    PeerChannelProbe *probe = context;
    probe->resumed_worker = xr_thread_current_id();
    ++probe->resumes;
    CHECK(dependency.kind == XRT_TASK_VALUE && !xrt_native_task_is_main());
    XrtChannelI64Result received = xrt_native_channel_i64_finish(&probe->receive,1);
    CHECK(!received.tag && received.value == INT64_C(-9000000000));
    XrtTaskResult result = {.value=received.value};
    CHECK(xrt_native_task_take_cancel(1,&result) == probe->cancel_ready);
    return (XrtTaskStep){.result=result};
}

static XrtTaskStep peer_channel_receive_start(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    PeerChannelProbe *probe = context;
    XrtSingleScheduler *s = xrt_execution_tasks();
    CHECK(!count && !xrt_native_task_is_main());
    probe->parked_worker = xr_thread_current_id();
    (void)xrt_native_channel_i64_recv_begin(s,probe->receiver,&probe->receive,1);
    CHECK(probe->receive.ready == XRT_TASK_PARKED && probe->receive.operation);
    XrtSingleTask *task = xrt_task_current(s);
    CHECK(task);
    probe->original_park = (XrtSinglePark){.task=task,.epoch=task->park_epoch};
    return (XrtTaskStep){.wait_for=probe->receive.ready,.resume=peer_channel_receive_resume,
        .frame=probe,.drop_frame=keep_main_probe};
}

static XrtTaskStep peer_channel_send_resume(void *context, XrtTaskResult dependency) {
    PeerChannelProbe *probe = context;
    XrtSingleScheduler *s = xrt_execution_tasks();
    probe->sending_worker = xr_thread_current_id();
    CHECK(dependency.kind == XRT_TASK_VALUE && !xrt_native_task_is_main());
    CHECK(probe->sending_worker != probe->parked_worker);
    xrt_native_sleep_finish(&probe->sleep,1);
    XrtChannelI64Wait sent = {0};
    (void)xrt_native_channel_i64_send_begin(s,probe->sender,INT64_C(-9000000000),&sent,1);
    CHECK(!sent.ready && !sent.operation && s->peer_first == probe->original_park.task);
    xrt_single_unpark(s,probe->original_park);
    if (probe->cancel_ready) xrt_native_task_cancel(probe->receive_task,1);
    CHECK(s->peer_first == s->peer_last && !s->first && !probe->resumes);
    return (XrtTaskStep){0};
}

static XrtTaskStep peer_channel_send_start(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    PeerChannelProbe *probe = context;
    CHECK(!count && !xrt_native_task_is_main() && xr_thread_current_id() == probe->parked_worker);
    xrt_native_sleep_begin(100,&probe->sleep,1);
    return (XrtTaskStep){.wait_for=probe->sleep.ready,.resume=peer_channel_send_resume,
        .frame=probe,.drop_frame=keep_main_probe};
}

static void ordinary_peer_channel(void *context) {
    XrtSingleScheduler *s = xrt_execution_tasks();
    s->requested_workers = 2;
    PeerChannelProbe probe = {.cancel_ready=context && *(const bool *)context};
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *entry = NULL;
    CHECK(xrt_managed_frame_enter(root,2,&entry) == XRT_MANAGED_OK);
    xrt_native_channel_i64_new(entry,0,0,1);
    CHECK(xrt_managed_slot_borrow(entry,0,&probe.sender) == XRT_MANAGED_OK && probe.sender);
    CHECK(xrt_managed_slot_borrow(entry,1,&probe.receiver) == XRT_MANAGED_OK && probe.receiver);
    XrtTaskId send_task = 0;
    CHECK(xrt_single_spawn(s,peer_channel_receive_start,&probe,0,NULL,0,&probe.receive_task) == XRT_MANAGED_OK);
    CHECK(xrt_single_spawn(s,peer_channel_send_start,&probe,0,NULL,0,&send_task) == XRT_MANAGED_OK);
    XrtTaskResult received = {0};
    CHECK(xrt_single_await(s,probe.receive_task,&received) == XRT_MANAGED_OK);
    CHECK(probe.resumes == 1 && probe.resumed_worker == probe.parked_worker && probe.resumed_worker != xr_thread_current_id());
    CHECK((received.kind == XRT_TASK_CANCELLED) == probe.cancel_ready);
    CHECK(probe.cancel_ready ? received.source_id == 1 : received.value == INT64_C(-9000000000));
    CHECK(xrt_native_task_await(send_task,1).kind == XRT_TASK_VALUE && s->suspensions == 2);
    CHECK(!probe.receive.ready && !s->peer_first && !s->peer_last);
    xrt_native_task_release(send_task,1);
    xrt_native_task_release(probe.receive_task,1);
    CHECK(!s->live && !s->frames && xrt_managed_frame_boundary(root) == entry);
    CHECK(xrt_managed_frame_leave(root,entry) == XRT_MANAGED_OK);
}

typedef struct OrdinaryAllocationProbe {
    bool await, ran;
} OrdinaryAllocationProbe;

static XrtTaskStep ordinary_allocation_task(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    OrdinaryAllocationProbe *probe = context;
    CHECK(!count && !probe->ran);
    probe->ran = true;
    return (XrtTaskStep){.result.value=42};
}

static void ordinary_worker_allocation_failure(void *context) {
    OrdinaryAllocationProbe *probe = context;
    XrtSingleScheduler *s = xrt_execution_tasks();
    s->requested_workers = 2;
    XrtTaskId id = 0;
    CHECK(xrt_single_spawn(s,ordinary_allocation_task,probe,0,NULL,0,&id) == XRT_MANAGED_OK);
    xrt_billing_owner_fail_after(s->billing,1);
    if (!probe->await) {
        xrt_native_task_release(id,1);
        return;
    }
    XrtTaskResult result = {.value=81};
    CHECK(xrt_single_await(s,id,&result) == XRT_MANAGED_OOM && result.value == 81);
    CHECK(!probe->ran && s->blocking_pool && s->first);
    xrt_billing_owner_fail_after(s->billing,SIZE_MAX);
    CHECK(xrt_single_await(s,id,&result) == XRT_MANAGED_OK && result.value == 42 && probe->ran);
    xrt_native_task_release(id,1);
}


static XrtTaskStep main_probe_resume(void *context, XrtTaskResult dependency) {
    MainTaskProbe *probe = context;
    CHECK(xrt_native_task_is_main() && xr_thread_current_id() == probe->owner && probe->visits == 2);
    CHECK(dependency.kind == XRT_TASK_VALUE && dependency.value == 41);
    ++probe->visits;
    return (XrtTaskStep){.result.value=42};
}

static XrtTaskStep main_probe_start(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    MainTaskProbe *probe = context;
    CHECK(!count && xrt_native_task_is_main() && xr_thread_current_id() == probe->owner && !probe->visits);
    ++probe->visits;
    return (XrtTaskStep){.wait_for=probe->ordinary,.resume=main_probe_resume,.frame=probe,.drop_frame=keep_main_probe};
}

static XrtTaskResult main_only_probe(const int64_t *args, uint32_t count) {
    CHECK(count == 1 && xrt_native_task_is_main());
    CHECK(!xrt_execution_tasks()->blocking_pool);
    return (XrtTaskResult){.value=args[0]};
}

static void main_task_routes(void *context) {
    (void)context;
    XrtSingleScheduler *s = xrt_execution_tasks();
    CHECK(xrt_native_task_is_main() && !s->main_thread && !s->blocking_pool);
    int64_t value = 17;
    XrtTaskId lone = xrt_native_task_spawn_main(main_only_probe,&value,1,1);
    CHECK(xrt_native_task_await(lone,1).value == value && !s->blocking_pool);
    xrt_native_task_release(lone,1);
    MainTaskProbe probe = {.owner=xr_thread_current_id()};
    XrtTaskId main = 0;
    CHECK(xrt_single_spawn(s,main_probe_background,&probe,0,NULL,0,&probe.ordinary) == XRT_MANAGED_OK);
    CHECK(xrt_single_spawn_main_at(s,main_probe_start,&probe,0,NULL,0,1,&main) == XRT_MANAGED_OK);
    xrt_native_task_name(main,"main",4);
    CHECK(xrt_native_task_await(main,1).value == 42 && probe.visits == 3);
    CHECK(s->suspensions == 1 && xrt_native_task_is_main() && !xrt_single_has_runnable(s));
    xrt_native_task_release(main,1);
    xrt_native_task_release(probe.ordinary,1);
}

typedef struct MainPressureProbe {
    BlockingProbe waiting;
    unsigned turns;
    bool entered;
} MainPressureProbe;

static XrtTaskStep main_pressure_worker(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)args;
    MainPressureProbe *probe = context;
    CHECK(!count && !xrt_native_task_is_main());
    if (!role) {
        XrtBlockingCall call = {.operation="probe_wait",.source_id=1};
        uint64_t thread = xr_thread_current_id();
        probe->entered = true;
        xrt_billing_owner_fail_after(probe->waiting.scheduler->billing,0);
        xrt_blocking_enter(&call);
        CHECK(call.pool);
        blocking_probe_wait(&probe->waiting,BLOCKING_FIRST,thread);
        xrt_blocking_leave(&call);
        CHECK(xr_thread_current_id() == thread);
    }
    CHECK(probe->turns == 3);
    return (XrtTaskStep){.result.value=(int64_t)role+1};
}

static XrtTaskStep main_pressure_turn(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)args;
    MainPressureProbe *probe = context;
    CHECK(!count && xrt_native_task_is_main() && role == probe->turns++);
    CHECK(probe->entered == (role != 0));
    if (role == 2) {
        xrt_billing_owner_fail_after(probe->waiting.scheduler->billing,SIZE_MAX);
        xr_mutex_lock(&probe->waiting.lock);
        probe->waiting.release[BLOCKING_FIRST] = true;
        xr_cond_broadcast(&probe->waiting.ready);
        xr_mutex_unlock(&probe->waiting.lock);
    }
    return (XrtTaskStep){0};
}

static void main_task_worker_allocation_failure(void *context) {
    (void)context;
    XrtSingleScheduler *s = xrt_execution_tasks();
    s->requested_workers = 1;
    s->blocking_limits = (XrtBlockingLimits){.initial=4,.maximum=4};
    MainPressureProbe probe = {.waiting.scheduler=s};
    xr_mutex_init(&probe.waiting.lock);
    xr_cond_init(&probe.waiting.ready);
    XrtTaskId workers[2] = {0}, main[3] = {0};
    for (uint32_t i = 0; i < 2; ++i)
        CHECK(xrt_single_spawn(s,main_pressure_worker,&probe,i,NULL,0,&workers[i]) == XRT_MANAGED_OK);
    for (uint32_t i = 0; i < 3; ++i)
        CHECK(xrt_single_spawn_main_at(s,main_pressure_turn,&probe,i,NULL,0,1,&main[i]) == XRT_MANAGED_OK);
    CHECK(xrt_native_task_await(workers[1],1).value == 2 && probe.turns == 3);
    CHECK(xrt_native_task_await(workers[0],1).value == 1);
    for (uint32_t i = 0; i < 2; ++i) xrt_native_task_release(workers[i],1);
    for (uint32_t i = 0; i < 3; ++i) xrt_native_task_release(main[i],1);
    xr_cond_destroy(&probe.waiting.ready);
    xr_mutex_destroy(&probe.waiting.lock);
}

#include "single_main_host_cases.h"
#include "single_main_callback_cases.h"

typedef struct MaskLanding {
    XrtSingleTask task;
    bool caught;
} MaskLanding;

static void fail_with_task_mask(void *context) {
    MaskLanding *probe = context;
    if (probe->caught) return;
    XrtTaskDispatch *dispatch = xrt_task_dispatch_for(xrt_execution_tasks());
    CHECK(dispatch);
    dispatch->task = &probe->task;
    xrt_native_task_mask_cleanup();
    xrt_arithmetic_panic(420, 1);
}

static bool catch_task_mask(void *context, XrtExecutionFailure *failure) {
    MaskLanding *probe = context;
    CHECK(failure->kind == XRT_FAILURE_TYPED_PANIC && xrt_native_task_cancel_masked());
    xrt_task_dispatch_for(xrt_execution_tasks())->task = NULL;
    probe->caught = true;
    xrt_execution_failure_drop(failure);
    return true;
}

static void root_mask_landing(void *context) {
    (void)context;
    MaskLanding probe = {0};
    XrtExecutionFailure failure = {0};
    CHECK(!xrt_native_task_cancel_masked());
    XrtTaskDispatch dispatch = {.scheduler=xrt_execution_tasks()};
    XrtTaskDispatch *previous = xrt_task_dispatch;
    xrt_task_dispatch = &dispatch;
    xrt_execution_loop(fail_with_task_mask, catch_task_mask, &probe, &failure);
    CHECK(probe.caught && !xrt_native_task_cancel_masked());
    xrt_task_dispatch = previous;
}

int main(int argc,char **argv) {
    CHECK(!xrt_native_task_is_main());
    XrtLocationOwner *locations=NULL;
    XrtSourceLocation loc={.path="task.xr",.path_length=7,.line=4,.column=2};
    if (argc==2) {
        XrtSourceMap map={.locations=&loc,.count=1};
        if (!strcmp(argv[1],"--main-callback-wrong-thread")) {
            xrt_run_standalone(&map,main_callback_cross_thread,NULL);
            return 2;
        }
        if (!strcmp(argv[1],"--blocking-scaled-growth")) {
            xrt_run_standalone(&map,scaled_blocking_growth,NULL);
            printf("scaled blocking growth: %u blocked calls, %u concurrent executor threads\n",
                (unsigned)BLOCKING_SCALED_WAITERS,(unsigned)BLOCKING_SCALED_EXECUTORS);
            return 0;
        }
        if (!strcmp(argv[1],"--blocking-exhaustion")) {
            BlockingProbeMode exhausted_limit = BLOCKING_EXHAUSTION;
            xrt_run_standalone(&map,nested_blocking_handoff,&exhausted_limit);
            fprintf(stderr,"blocking exhaustion unexpectedly returned\n");
            return 1;
        }
        xrt_run_standalone(&map,detached_failure,argv[1]);
        return 0;
    }
    CHECK(xrt_locations_create(&loc,1,&locations)==XRT_LOCATION_OK);
    XrtExecutionFailure failure={0};
    CHECK(xrt_run_embedded(locations,&failure,basic,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,root_mask_landing,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,ordinary_worker_resume,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,ordinary_worker_timer_handoff,NULL)==XRT_EXECUTION_COMPLETED);
    bool deny_timer_peer = true;
    CHECK(xrt_run_embedded(locations,&failure,ordinary_worker_timer_handoff,&deny_timer_peer)==
        XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,ordinary_frame_root_failure,NULL)==XRT_EXECUTION_COMPLETED);
    bool deny_frame_root = true;
    CHECK(xrt_run_embedded(locations,&failure,ordinary_frame_root_failure,&deny_frame_root)==XRT_EXECUTION_COMPLETED);
    XrtValueRoot parallel_values = {0};
    CHECK(xrt_run_embedded_owned(locations,&failure,parallel_frame_roots,NULL,&parallel_values)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_value_root_empty(&parallel_values));
    CHECK(xrt_run_embedded(locations,&failure,ordinary_peer_channel,NULL)==XRT_EXECUTION_COMPLETED);
    bool cancel_peer_ready = true;
    CHECK(xrt_run_embedded(locations,&failure,ordinary_peer_channel,&cancel_peer_ready)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,ordinary_atomic_roundtrip,NULL)==XRT_EXECUTION_COMPLETED);
    bool fail_atomic_roundtrip = true;
    CHECK(xrt_run_embedded(locations,&failure,ordinary_atomic_roundtrip,&fail_atomic_roundtrip)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,ordinary_atomic_argument_failure,NULL)==XRT_EXECUTION_COMPLETED);
    OrdinaryAllocationProbe await_ordinary = {.await=true};
    CHECK(xrt_run_embedded(locations,&failure,ordinary_worker_allocation_failure,&await_ordinary)==
        XRT_EXECUTION_COMPLETED && await_ordinary.ran);
    OrdinaryAllocationProbe drain_ordinary = {0};
    CHECK(xrt_run_embedded(locations,&failure,ordinary_worker_allocation_failure,&drain_ordinary)==
        XRT_EXECUTION_FAILURE && !drain_ordinary.ran);
    CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.status == XR_XIR_VALUE_OOM);
    xrt_execution_failure_drop(&failure);
    CHECK(xrt_run_embedded(locations,&failure,main_task_routes,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,main_task_worker_allocation_failure,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,main_host_wakes,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,main_host_install_from_root_step,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,main_host_uninstall_waits,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,main_host_timer,NULL)==XRT_EXECUTION_COMPLETED);
    main_host_failure_waits(locations);
    CHECK(xrt_run_embedded(locations,&failure,main_callback_reentrant,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,main_callback_hosted_guest,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,main_callback_hosted,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(runs==3);
    CHECK(xrt_run_embedded(locations, &failure, nested_blocking_handoff, NULL) == XRT_EXECUTION_COMPLETED);
    BlockingProbeMode cancelled_blocker = BLOCKING_CANCELLED;
    CHECK(xrt_run_embedded(locations, &failure, nested_blocking_handoff, &cancelled_blocker) == XRT_EXECUTION_COMPLETED);
    BlockingProbeMode growing_limit = BLOCKING_GROWTH;
    CHECK(xrt_run_embedded(locations, &failure, nested_blocking_handoff, &growing_limit) == XRT_EXECUTION_COMPLETED);
    BlockingProbeMode hard_limit = BLOCKING_BACKPRESSURE;
    CHECK(xrt_run_embedded(locations, &failure, nested_blocking_handoff, &hard_limit) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations, &failure, blocking_without_work, NULL) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations, &failure, blocking_compensates_scalar, NULL) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations, &failure, blocking_compensates_scalar, &failure) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations, &failure, blocking_bootstrap_with_backlog, NULL) == XRT_EXECUTION_COMPLETED);
    scalar_deque_transfer();
    CHECK(xrt_run_embedded(locations,&failure,scalar_handoff,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations, &failure, scalar_scope_handoff, NULL) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,scalar_cancel_inflight,NULL)==XRT_EXECUTION_COMPLETED && atomic_load(&scalar_returned));
    CHECK(xrt_run_embedded(locations,&failure,scalar_cancel_inflight,&failure)==XRT_EXECUTION_COMPLETED && atomic_load(&scalar_returned));
    CHECK(xrt_run_embedded(locations,&failure,scalar_allocation_failure,NULL)==XRT_EXECUTION_FAILURE);
    xrt_execution_failure_drop(&failure);
    CHECK(xrt_run_embedded(locations,&failure,scalar_cancel_published,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,scalar_owned_rollback,NULL)==XRT_EXECUTION_COMPLETED);
    unsigned lane_counts[]={3,5,8};
    for (unsigned i=0;i<3;++i)
        CHECK(xrt_run_embedded(locations,&failure,scalar_handoff_group,&lane_counts[i])==XRT_EXECUTION_COMPLETED);
    XrtManagedHeader *array=NULL;
    CHECK(xrt_run_embedded(locations, &failure, array_result_promise, NULL) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations, &failure, array_result_promise, &failure) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations, &failure, all_result_publication, NULL) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,string_task_array_owners,NULL) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,first_copy_failure,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,first_cancel_waiter,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,first_cancel_waiter,&failure)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,task_all_checked_inputs,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,task_all_checked_inputs,&failure)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,task_all_ready_failures,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,task_all_allocation_failure,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,task_array_first,NULL)==XRT_EXECUTION_COMPLETED);
    XrtValueRoot aggregate_values = {0};
    CHECK(xrt_run_embedded_owned(locations,&failure,task_literal_aggregate_failure,NULL,&aggregate_values)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded_owned(locations,&failure,task_literal_aggregate_failure,&aggregate_values,&aggregate_values)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,task_array_owners,&array)==XRT_EXECUTION_COMPLETED && array);
    CHECK(xrt_run_embedded(locations,&failure,task_array_other_execution,array)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,string_observations,NULL)==XRT_EXECUTION_COMPLETED);
    XrtManagedHeader *observations[2] = {0};
    CHECK(xrt_run_embedded(locations,&failure,observe_failure,observations)==XRT_EXECUTION_COMPLETED);
    inspect_failure_after_shutdown(observations);
    CHECK(xrt_run_embedded(locations,&failure,scope_kernel,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,direct_calls,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,fanout,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,promise_fanout,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,panic_task,NULL)==XRT_EXECUTION_FAILURE);
    CHECK(failure.kind==XRT_FAILURE_TYPED_PANIC && failure.detail.panic.code==420 && failure.detail.panic.source_id==1);
    xrt_execution_failure_drop(&failure);
    CHECK(xrt_run_embedded(locations,&failure,cancel_task,NULL)==XRT_EXECUTION_FAILURE);
    CHECK(failure.kind==XRT_FAILURE_VALUE && failure.detail.value.status==XR_XIR_VALUE_CANCELLED &&
        failure.detail.value.source_id==1);
    xrt_execution_failure_drop(&failure);
    XrtValueRoot limited={.byte_limit=1};
    CHECK(xrt_run_embedded_owned(locations,&failure,deny_alloc,NULL,&limited)==XRT_EXECUTION_FAILURE);
    CHECK(failure.kind==XRT_FAILURE_VALUE && failure.detail.value.status==XR_XIR_VALUE_MEMORY_LIMIT);
    CHECK(failure.detail.value.source_id==1 && xrt_value_root_empty(&limited));
    xrt_execution_failure_drop(&failure);
    OwnedArgument success={0}, panic={.panic=true}, queued={0}, denied={0};
    CHECK(xrt_run_embedded(locations,&failure,submit_argument,&success)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,submit_argument,&panic)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,discard_queue,&queued)==XRT_EXECUTION_COMPLETED);
    CHECK(!queued.started && queued.released==1);
    CHECK(xrt_run_embedded_owned(locations,&failure,submit_argument,&denied,&limited)==XRT_EXECUTION_FAILURE);
    CHECK(!denied.started && denied.released==1);
    CHECK(failure.kind==XRT_FAILURE_VALUE && failure.detail.value.status==XR_XIR_VALUE_MEMORY_LIMIT);
    xrt_execution_failure_drop(&failure);
    xrt_locations_release(locations);
    return 0;
}
