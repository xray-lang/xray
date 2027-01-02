/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "xray_native_entries.h"
#include "runtime/native/xnative_task.h"
#include "runtime/native/xnative_execution.h"
#include <stdio.h>
#include <stdlib.h>
#include "../vm/vm_death.h"
#include "runtime_entries.h"
#define SLEEP_OOM VM_VALUE_FAILURE(3,"sleep.xr:1:1")
#define SLEEP_CLOCK "xray: host clock monotonic read failed at sleep.xr:1:1\n"
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)
#define OK(c) CHECK((c) == XRT_MANAGED_OK)
#define MS UINT64_C(1000000)

typedef struct Clock {
    uint64_t now, slept;
    unsigned reads, sleeps;
    bool stopped;
    XrtScheduler *pending_during_sleep;
} Clock;
typedef struct Observation {
    Clock *clock;
    unsigned calls;
    uint64_t at;
    XrtTimerEvent event;
} Observation;
static uint64_t read_time(void *arg) {
    Clock *clock = arg;
    ++clock->reads;
    return clock->now;
}
static void sleep_time(void *arg, uint64_t delay) {
    Clock *clock = arg;
    CHECK(delay > 0);
    if (clock->pending_during_sleep) CHECK(xrt_sched_has_runnable(clock->pending_during_sleep));
    ++clock->sleeps;
    if (!clock->stopped) { clock->slept += delay; clock->now += delay; }
}
static void mark(void *arg, XrtTimerEvent event) {
    Observation *o = arg;
    ++o->calls; o->at = o->clock->now; o->event = event;
}
static void due_after_cascade(XrtScheduler *s, Clock *clock) {
    XrtTimerEntry entry = {0};
    Observation outcome = {.clock=clock};
    uint64_t generation = 0;
    clock->now = 2 * MS;
    OK(xrt_sched_timer_arm_wake(s,&entry,1030,mark,&outcome,&generation));
    /* The coarse transition at 1024 only moves the entry down a level. */
    clock->now = 1024 * MS;
    CHECK(!xrt_sched_timer_run(s) && !outcome.calls && entry.wheel);
    clock->now = 1031 * MS;
    CHECK(!xrt_sched_timer_run(s) && !outcome.calls && entry.wheel);
    clock->now = 1032 * MS;
    CHECK(xrt_sched_timer_run(s));
    CHECK(outcome.calls == 1 && outcome.at == clock->now && outcome.event == XRT_TIMER_DUE);
    CHECK(!xrt_sched_timer_pending(s));
}
static void tick_boundaries(XrtScheduler *s, Clock *clock) {
    const int64_t delays[] = {1048591, 1025, 1023, 7, 1, INT64_C(34560000000)};
    enum { N = sizeof(delays) / sizeof(delays[0]) };
    XrtTimerEntry entries[N] = {0};
    Observation outcomes[N] = {0};
    uint64_t generation[N] = {0};
    uint64_t start = clock->now;
    for (unsigned i = 0; i < N; ++i) {
        outcomes[i].clock = clock;
        OK(xrt_sched_timer_arm_wake(s, entries+i, delays[i], mark, outcomes+i, generation+i));
    }
    CHECK(xrt_sched_timer_cancel(entries+2, generation[2]));
    CHECK(!xrt_sched_timer_cancel(entries+2, generation[2]));
    uint64_t fresh;
    OK(xrt_sched_timer_arm_wake(s, entries+2, 4, mark, outcomes+2, &fresh));
    CHECK(fresh != generation[2] && !xrt_sched_timer_cancel(entries+2, generation[2]));
    xrt_sched_timer_step(s, false); CHECK(!clock->sleeps);
    while (xrt_sched_timer_pending(s)) xrt_sched_timer_step(s, true);
    for (unsigned i = 0; i < N; ++i) {
        uint64_t expected = start + (uint64_t)(i == 2 ? 4 : delays[i]) * MS;
        CHECK(outcomes[i].calls == 1 && outcomes[i].event == XRT_TIMER_DUE);
        CHECK(outcomes[i].at >= expected && outcomes[i].at - expected < MS);
        CHECK(!entries[i].wheel);
    }
    CHECK(clock->slept == outcomes[5].at - start);
}
static void bounds_and_budget(XrtScheduler *s, Clock *clock) {
    XrtTimerEntry entries[200] = {0};
    Observation o = {.clock=clock};
    uint64_t generation = 0;
    unsigned reads = clock->reads;
    OK(xrt_sched_timer_arm_wake(s, entries, -1, mark, &o, &generation));
    CHECK(o.calls == 1 && o.event == XRT_TIMER_DUE && reads == clock->reads);
    o = (Observation){.clock=clock};
    OK(xrt_sched_timer_arm_wake(s, entries, 0, mark, &o, &generation));
    CHECK(o.calls == 1 && o.event == XRT_TIMER_DUE && reads == clock->reads);
    for (unsigned i = 0; i < 200; ++i) OK(xrt_sched_timer_arm_wake(s, entries+i, 1, mark, &o, &generation));
    clock->now += 2 * MS;
    xrt_sched_timer_step(s, false); CHECK(o.calls == 129);
    xrt_sched_timer_step(s, false); CHECK(o.calls == 201 && !xrt_sched_timer_pending(s));
}
/* An entry armed under the scheduler lock is notified under it, even by a
 * run that starts without the lock. */
typedef struct LockProbe {
    XrtScheduler *scheduler;
    bool locked;
    unsigned calls;
} LockProbe;
static void note_lock(void *arg, XrtTimerEvent event) {
    LockProbe *probe = arg;
    CHECK(event == XRT_TIMER_DUE);
    CHECK(!probe->locked || xrt_sched_lock_depth(probe->scheduler));
    ++probe->calls;
}
static void locked_entries_take_the_lock(XrtScheduler *s, Clock *clock) {
    XrtTimerEntry entries[4] = {0};
    uint64_t generation[4] = {0};
    LockProbe probes[4];
    for (unsigned i = 0; i < 4; ++i) probes[i] = (LockProbe){.scheduler=s, .locked=i == 1 || i == 2};
    OK(xrt_sched_timer_arm_wake(s, entries, 1, note_lock, probes, generation));
    xrt_sched_lock(s);
    OK(xrt_sched_timer_arm(s, entries+1, 1, note_lock, probes+1, generation+1));
    OK(xrt_sched_timer_arm(s, entries+2, 3, note_lock, probes+2, generation+2));
    xrt_sched_unlock(s);
    OK(xrt_sched_timer_arm_wake(s, entries+3, 3, note_lock, probes+3, generation+3));
    clock->now += 2 * MS;
    CHECK(xrt_sched_timer_run(s) && probes[0].calls == 1 && probes[1].calls == 1);
    CHECK(!xrt_sched_lock_depth(s) && !probes[2].calls && !probes[3].calls);
    xrt_sched_lock(s);
    CHECK(xrt_sched_timer_cancel(entries+2, generation[2]) && !xrt_sched_timer_cancel(entries+2, generation[2]));
    xrt_sched_unlock(s);
    clock->now += 2 * MS;
    CHECK(xrt_sched_timer_run(s) && !probes[2].calls && probes[3].calls == 1);
    CHECK(!xrt_sched_timer_run(s) && !xrt_sched_timer_pending(s));
}
static void failures_and_shutdown(XrtScheduler *s, Clock *clock) {
    XrtTimerEntry e = {0};
    Observation o = {.clock=clock};
    uint64_t gen = 0;
    uint64_t real = clock->now;
    OK(xrt_sched_timer_arm_wake(s, &e, 5, mark, &o, &gen));
    clock->now = real - 1; xrt_sched_timer_step(s, false);
    CHECK(o.calls == 1 && o.event == XRT_TIMER_CLOCK_FAILED && !e.wheel);
    clock->now = 0;
    OK(xrt_sched_timer_arm_wake(s, &e, 2, mark, &o, &gen));
    CHECK(o.calls == 2 && o.event == XRT_TIMER_CLOCK_FAILED && !e.wheel);
    clock->now = real;
    OK(xrt_sched_timer_arm_wake(s, &e, 1, mark, &o, &gen));
    clock->stopped = true;
    xrt_sched_timer_step(s, true);
    CHECK(o.calls == 3 && o.event == XRT_TIMER_CLOCK_FAILED);
    clock->stopped = false;
    OK(xrt_sched_timer_arm_wake(s, &e, 1, mark, &o, &gen));
    xrt_sched_dispose(s);
    CHECK(o.calls == 4 && o.event == XRT_TIMER_SHUTDOWN && !e.wheel);
}
static void start_sleep(void *context) {
    sleep_begin_wait(context, 8);
}
static void finish_sleep(void *context) {
    xrt_time_sleep(context, 0, 1);
}
static void spill_sleep(void *context) {
    (void)xrt_native_wait_spill(64, context, 1);
}
/* Waits as the root until the sleep wakes it. The caller ends the sleep. */
static void await_sleep(XrtScheduler *scheduler, XrtNativeWait *wait) {
    XrtTaskResult wake = {0};
    OK(xrt_sched_await(scheduler, wait->ready, &wake));
    xrt_native_wait_resume(wait, wake);
}
typedef struct SleepWinnerProbe {
    Clock *clock;
    XrtTaskHandle task;
    XrtNativeWait wait;
} SleepWinnerProbe;
static void keep_winner(void *context) { (void)context; }
static XrtTaskStep late_cancel_resume(void *context, XrtTaskResult wake) {
    SleepWinnerProbe *probe = context;
    CHECK(wake.kind == XRT_TASK_VALUE);
    sleep_end_wait(&probe->wait, wake);
    CHECK(!probe->wait.request && xrt_exec_current()->status == XRT_STATUS_OK);
    /* The winning timer leaves a later request for the next unmasked check. */
    bool mask = xrt_native_task_mask_cleanup();
    CHECK(!xrt_native_task_checkpoint_status(1));
    xrt_native_task_restore_cleanup_mask(mask);
    CHECK(xrt_native_task_checkpoint_status(1) == XRT_STATUS_CANCEL);
    XrtExecutionFailure failure = {0};
    xrt_exec_take(xrt_exec_current(), &failure);
    CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.status == XR_XIR_VALUE_CANCELLED &&
        failure.detail.value.source_id == 1);
    xrt_execution_failure_drop(&failure);
    return (XrtTaskStep){.result={.value=42}};
}
static XrtTaskStep late_cancel_worker(void *context, uint32_t worker, const int64_t *arguments, uint32_t count) {
    (void)worker;
    (void)arguments;
    CHECK(!count);
    SleepWinnerProbe *probe = context;
    XrtScheduler *scheduler = xrt_execution_tasks();
    sleep_begin_wait(&probe->wait, 2);
    CHECK(probe->wait.ready == XRT_TASK_PARKED);
    probe->clock->now += 2 * MS;
    xrt_sched_timer_step(scheduler, false);
    CHECK(!xrt_sched_timer_pending(scheduler));
    OK(xrt_sched_cancel(scheduler, probe->task, 1));
    return (XrtTaskStep){.wait_for=probe->wait.ready, .resume=late_cancel_resume, .frame=probe,
        .drop_frame=keep_winner, .wait_source=1};
}

static void sleep_outcomes(Clock *clock, XrtScheduler *scheduler) {
    const XrtBillingStats before = xrt_billing_owner_stats(scheduler->billing);
    const size_t cached = xrt_sched_meta_held(scheduler);
    XrtNativeWait token = {0};
    sleep_begin_wait(&token, 0);
    CHECK(!token.ready);
    sleep_begin_wait(&token, -1);
    CHECK(!token.ready);
    SleepWinnerProbe probe = {.clock=clock};
    OK(sched_spawn(scheduler, late_cancel_worker, &probe, 0, NULL, 0, &probe.task));
    XrtTaskResult result = {0};
    OK(xrt_sched_await(scheduler, probe.task, &result));
    CHECK(result.kind == XRT_TASK_VALUE && result.value == 42);
    OK(xrt_sched_release(scheduler, probe.task));
    const XrtBillingStats after = xrt_billing_owner_stats(scheduler->billing);
    CHECK(after.bytes - xrt_sched_meta_held(scheduler) == before.bytes - cached && after.blocks == before.blocks);
}

static void parked_sleep_outcomes(Clock *clock, XrtScheduler *scheduler) {
    XrtBillingStats before = xrt_billing_owner_stats(scheduler->billing);
    size_t cached = xrt_sched_meta_held(scheduler);
    size_t live = xrt_sched_live(scheduler);
    XrtNativeWait token = {0};
    uint64_t start = clock->now;
    CHECK(!xrt_sched_has_runnable(scheduler));
    xrt_time_sleep(&token, 2, 1);
    XrtBillingStats armed = xrt_billing_owner_stats(scheduler->billing);
    CHECK(token.ready == XRT_TASK_PARKED && xrt_sched_live(scheduler) == live);
    /* One sleep record, charged exactly or from a processor's metadata
     * cache and billing credit. */
    size_t charged = armed.bytes - xrt_sched_meta_held(scheduler) - (before.bytes - cached);
    CHECK(charged > 0 && charged <= 256 && armed.blocks - before.blocks <= 1);
#if defined(XR_BUILD_ASAN)
    /* The parked sleep must own an individual block visible to ASan. */
    CHECK(armed.blocks == before.blocks + 1);
#endif
    CHECK(xrt_sched_has_runnable(scheduler));
    /* The clock callback can inspect the still-pending timer without taking
     * the idle lock recursively from the entry's quiescence check. */
    clock->pending_during_sleep = scheduler;
    await_sleep(scheduler, &token);
    clock->pending_during_sleep = NULL;
    finish_sleep(&token);
    CHECK(!token.ready && clock->now == start + 2 * MS && !xrt_sched_has_runnable(scheduler));

    xrt_time_sleep(&token, 8, 1);
    CHECK(token.ready);
    xrt_billing_owner_fail_after(scheduler->billing, 0);
    VM_FATAL(xrt_native_wait_spill(64,&token,1), SLEEP_OOM);
    xrt_native_wait_drop(&token);
    xrt_billing_owner_fail_after(scheduler->billing, SIZE_MAX);
    CHECK(!token.ready && !xrt_sched_timer_pending(scheduler));

    clock->now = 0;
    VM_FATAL(xrt_time_sleep(&token, 8, 1), SLEEP_CLOCK);
    clock->now = start + 2 * MS;
    xrt_time_sleep(&token, 2, 1);
    await_sleep(scheduler, &token);
    finish_sleep(&token);
    CHECK(clock->now == start + 4 * MS);
    XrtBillingStats after = xrt_billing_owner_stats(scheduler->billing);
    CHECK(xrt_sched_live(scheduler) == live && after.bytes - xrt_sched_meta_held(scheduler) == before.bytes - cached &&
            after.blocks == before.blocks);
}

static void sleep_contract(void *context) {
    Clock *clock = context;
    XrtScheduler *scheduler = xrt_execution_tasks();
    OK(xrt_sched_timer_clock(scheduler, (XrtTimerClock){read_time, sleep_time, clock}));
    XrtNativeWait token = {0};
    sleep_begin_wait(&token, 0);
    CHECK(!token.ready && !token.request && !clock->reads && !xrt_sched_live(scheduler));
    uint64_t start = clock->now;
    start_sleep(&token);
    CHECK(token.ready && xrt_sched_timer_pending(scheduler));
    await_sleep(scheduler, &token);
    finish_sleep(&token);
    CHECK(!token.ready && !xrt_sched_live(scheduler) && clock->now == start + 8 * MS);

    XrtBillingStats before = xrt_billing_owner_stats(scheduler->billing);
    size_t cached = xrt_sched_meta_held(scheduler);
    /* A finite budget forces exact billing even with a hot metadata cache. */
    XrtExecutionFailure failure = {0};
    if (vm_death_name) {
        for (unsigned n = 0; n < 8; ++n) {
            if (vm_death_enter(__func__, 0, n + 1, "-", SLEEP_OOM)) {
                xrt_billing_owner_fail_after(scheduler->billing, n);
                (void)xrt_execution_task_guard(start_sleep, &token, &failure);
                exit(2);
            }
        }
    }
    xrt_billing_owner_fail_after(scheduler->billing, 7);
    CHECK(xrt_execution_task_guard(start_sleep, &token, &failure));
    size_t sites = 7 - xrt_billing_owner_stats(scheduler->billing).fail_after;
    CHECK(sites && sites < 8);
    if (!vm_death_name) {
        for (unsigned n = 0; n < sites; ++n)
            (void)vm_death_enter(__func__, 0, n + 1, "-", SLEEP_OOM);
    }
    xrt_billing_owner_fail_after(scheduler->billing, 0);
    VM_FATAL(xrt_execution_task_guard(spill_sleep, &token, &failure), SLEEP_OOM);
    xrt_native_wait_drop(&token);
    xrt_billing_owner_fail_after(scheduler->billing, SIZE_MAX);
    XrtBillingStats after = xrt_billing_owner_stats(scheduler->billing);
    CHECK(!xrt_sched_live(scheduler) && !token.ready && !xrt_sched_timer_pending(scheduler));
    CHECK(after.bytes - xrt_sched_meta_held(scheduler) == before.bytes - cached &&
        after.blocks == before.blocks);
    sleep_outcomes(clock,scheduler);
    parked_sleep_outcomes(clock,scheduler);
    start_sleep(&token);
    clock->stopped = true;
    await_sleep(scheduler, &token);
    VM_FATAL(xrt_execution_task_guard(finish_sleep, &token, &failure), SLEEP_CLOCK);
    xrt_native_wait_drop(&token);
    clock->stopped = false;
    start_sleep(&token);
    xrt_sched_timer_dispose(scheduler);
    await_sleep(scheduler, &token);
    CHECK(!xrt_execution_task_guard(finish_sleep, &token, &failure));
    CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.status == XR_XIR_VALUE_CANCELLED);
    xrt_execution_failure_drop(&failure);
    clock->now = 0;
    VM_FATAL(xrt_execution_task_guard(start_sleep, &token, &failure), SLEEP_CLOCK);
}
static void sleep_contract_test(void) {
    XrtSourceLocation source = {.path="sleep.xr", .path_length=8, .line=1, .column=1};
    XrtLocationOwner *locations = NULL;
    CHECK(xrt_locations_create(&source, 1, &locations) == XRT_LOCATION_OK);
    Clock clock = {.now=10 * MS};
    XrtExecutionFailure failure = {0};
    CHECK(run_embedded(locations, &failure, sleep_contract, &clock) == XRT_EXECUTION_COMPLETED);
    xrt_locations_release(locations);
}
static XrtTaskStep timeout_value(void *context) {
    Clock *clock = context;
    clock->now += 20 * MS;
    return (XrtTaskStep){.result={.kind=XRT_TASK_VALUE,.value=42}};
}

typedef struct TimeoutInput {
    Clock *clock;
    XrtNativeWait wait;
    bool cancelled;
} TimeoutInput;

static void timeout_input_drop(void *context) {
    TimeoutInput *input = context;
    xrt_native_wait_drop(&input->wait);
}

static XrtTaskStep timeout_input_resume(void *context, XrtTaskResult dependency) {
    TimeoutInput *input = context;
    if (dependency.kind == XRT_TASK_CANCELLED) {
        input->cancelled = true;
        return (XrtTaskStep){.result=dependency};
    }
    xrt_native_wait_resume(&input->wait, dependency);
    xrt_time_sleep(&input->wait, 0, 1);
    return (XrtTaskStep){.result={.kind=XRT_TASK_VALUE,.value=42}};
}

static XrtTaskStep timeout_input_start(void *context) {
    TimeoutInput *input = context;
    input->clock->now += 20 * MS;
    xrt_time_sleep(&input->wait, 4, 1);
    return (XrtTaskStep){.wait_for=input->wait.ready,.resume=timeout_input_resume,
        .frame=input,.drop_frame=timeout_input_drop};
}

static XrtTaskStep timeout_start_queued_input(void *context, uint32_t function,
    const int64_t *arguments, uint32_t count) {
    (void)function; (void)arguments; (void)count;
    return timeout_input_start(context);
}

static XrtTaskStep timeout_start_queued_value(void *context, uint32_t function,
    const int64_t *arguments, uint32_t count) {
    (void)function; (void)arguments; (void)count;
    return timeout_value(context);
}

typedef struct TimeoutStartFrame {
    XrtTaskHandle input;
    bool *dropped;
} TimeoutStartFrame;

static void timeout_start_drop(void *context) {
    TimeoutStartFrame *frame = context;
    xrt_native_task_unwind_release(frame->input,1);
    *frame->dropped = true;
    xrt_native_task_frame_free(frame);
    if (vm_death_name) {
        CHECK(!xrt_sched_frames_held(xrt_execution_tasks()));
        fputs("retired ", stderr);
        fflush(stderr);
    }
}

static void timeout_start_fails(void *context) {
    TimeoutStartFrame *frame = context;
    (void)xrt_native_task_timeout_start(frame->input,100,1,frame,timeout_start_drop);
}

static XrtTaskStep timeout_start_business_error(void *context, uint32_t worker,
    const int64_t *arguments, uint32_t count) {
    (void)context; (void)worker; (void)arguments; (void)count;
    return (XrtTaskStep){.result={.kind=XRT_TASK_ERROR,.value=0}};
}

/* The wait tells only whether the time ran out. The task keeps its outcome,
 * which its owner reads like that of any finished task. */
static XrtTaskResult timeout_outcome(XrtScheduler *s, XrtTaskHandle task, XrtTaskHandle observation, uint8_t expired) {
    XrtTaskResult result = {0};
    OK(xrt_sched_await(s,observation,&result));
    CHECK(result.kind == XRT_TASK_VALUE && result.value == expired);
    CHECK(xrt_native_task_timeout_finish(observation,result,1) == expired);
    OK(xrt_sched_await(s,task,&result));
    OK(xrt_sched_release(s,task));
    OK(xrt_sched_drain(s));
    CHECK(!xrt_sched_live(s) && !xrt_sched_timer_pending(s));
    return result;
}

static void timeout_contract(void *context) {
    Clock *clock = context;
    XrtScheduler *s = xrt_execution_tasks();
    OK(xrt_sched_timer_clock(s,(XrtTimerClock){read_time,sleep_time,clock}));
    XrtTaskResult result = {0};
    XrtTaskHandle task = 0, observation = 0;
    bool ready = false;
    OK(sched_spawn(s,timeout_start_queued_value,clock,0,NULL,0,&task));
    OK(xrt_sched_await(s,task,&result));
    uint64_t start = clock->now;
    OK(xrt_sched_task_timeout(s,task,0,1,&observation));
    OK(xrt_sched_poll(s,observation,&ready,&result));
    CHECK(ready);
    result = timeout_outcome(s,task,observation,0);
    CHECK(result.kind == XRT_TASK_VALUE && result.value == 42 && clock->now == start);

    /* Register before the worker runs. Exercise both sides of the
     * 100 ms deadline under the controlled scheduler clock. */
    for (unsigned late_start = 0; late_start < 2; ++late_start) {
        task = 0; observation = 0;
        TimeoutInput input = {.clock=clock};
        start = clock->now;
        OK(sched_spawn(s,timeout_start_queued_input,&input,0,NULL,0,&task));
        OK(xrt_sched_task_timeout(s,task,100,1,&observation));
        if (late_start) clock->now += 101 * MS;
        result = timeout_outcome(s,task,observation,late_start != 0);
        if (late_start) {
            CHECK(result.kind == XRT_TASK_CANCELLED && clock->now >= start + 101 * MS);
        } else {
            CHECK(result.kind == XRT_TASK_VALUE && result.value == 42 && clock->now == start + 24 * MS);
        }
    }

    task = 0; observation = 0;
    OK(sched_spawn(s,timeout_start_business_error,NULL,0,NULL,0,&task));
    OK(xrt_sched_task_timeout(s,task,1,1,&observation));
    result = timeout_outcome(s,task,observation,0);
    CHECK(result.kind == XRT_TASK_ERROR && result.value == 0);

    /* No time at all: a task that has not finished does not start any more. */
    task = 0; observation = 0;
    TimeoutInput late = {.clock=clock};
    start = clock->now;
    OK(sched_spawn(s,timeout_start_queued_input,&late,0,NULL,0,&task));
    OK(xrt_sched_task_timeout(s,task,0,1,&observation));
    result = timeout_outcome(s,task,observation,1);
    CHECK(result.kind == XRT_TASK_CANCELLED && clock->now == start);

    /* The time counts from the call. The input computes for 20 ms and then
     * sleeps for 4, and both are a part of it. */
    const int64_t delays[] = {3, 23, 25};
    for (unsigned i = 0; i < sizeof(delays) / sizeof(delays[0]); ++i) {
        task = 0; observation = 0;
        TimeoutInput input = {.clock=clock};
        start = clock->now;
        OK(sched_spawn(s,timeout_start_queued_input,&input,0,NULL,0,&task));
        OK(xrt_sched_task_timeout(s,task,delays[i],1,&observation));
        result = timeout_outcome(s,task,observation,i != 2);
        CHECK(result.kind == (i == 2 ? XRT_TASK_VALUE : XRT_TASK_CANCELLED));
        CHECK(clock->now == start + (uint64_t)(i == 0 ? 20 : i == 1 ? 23 : 24) * MS);
        CHECK(input.cancelled == (i != 2));
    }

    task = 0; observation = 0;
    OK(sched_spawn(s,timeout_start_queued_value,clock,0,NULL,0,&task));
    OK(xrt_sched_cancel(s,task,6));
    OK(xrt_sched_task_timeout(s,task,100,1,&observation));
    result = timeout_outcome(s,task,observation,0);
    CHECK(result.kind == XRT_TASK_CANCELLED && result.source_id == 6);

    task = 0;
    bool fresh_dropped = false;
    OK(sched_spawn(s,timeout_start_queued_value,clock,0,NULL,0,&task));
    OK(xrt_sched_retain(s,task));
    void *storage = NULL;
    CHECK(xrt_native_task_frame_allocate_checked(sizeof(TimeoutStartFrame), &storage) == XRT_MANAGED_OK);
    TimeoutStartFrame *frame = storage;
    *frame = (TimeoutStartFrame){.input=task,.dropped=&fresh_dropped};
    XrtExecutionFailure failed_start = {0};
    xrt_billing_owner_fail_after(s->billing,0);
    VM_FATAL(xrt_execution_task_guard(timeout_start_fails,frame,&failed_start),
        "retired " VM_VALUE_FAILURE(3,"timeout.xr:1:1"));
    timeout_start_drop(frame);
    xrt_billing_owner_fail_after(s->billing,SIZE_MAX);
    CHECK(fresh_dropped && !xrt_sched_frames_held(s));
    OK(xrt_sched_await(s,task,&result));
    CHECK(result.kind == XRT_TASK_VALUE && result.value == 42);
    OK(xrt_sched_release(s,task));
    OK(xrt_sched_drain(s));
    CHECK(!xrt_sched_live(s));

    for (size_t budget = 0; budget < 5; ++budget) {
        task = 0; observation = 0;
        OK(sched_spawn(s,timeout_start_queued_value,clock,0,NULL,0,&task));
        xrt_billing_owner_fail_after(s->billing,budget);
        XrtManagedStatus status = xrt_sched_task_timeout(s,task,20,1,&observation);
        xrt_billing_owner_fail_after(s->billing,SIZE_MAX);
        if (status == XRT_MANAGED_OK) {
            CHECK(observation);
            OK(xrt_sched_release(s,observation));
        } else CHECK(status == XRT_MANAGED_OOM && !observation);
        OK(xrt_sched_await(s,task,&result));
        CHECK(result.kind == (status == XRT_MANAGED_OK ? XRT_TASK_CANCELLED : XRT_TASK_VALUE));
        OK(xrt_sched_release(s,task));
        OK(xrt_sched_drain(s));
        CHECK(!xrt_sched_live(s) && !xrt_sched_timer_pending(s));
    }
}

static void task_timeout_contract_test(void) {
    XrtSourceLocation source = {.path="timeout.xr",.path_length=10,.line=1,.column=1};
    XrtLocationOwner *locations = NULL;
    CHECK(xrt_locations_create(&source,1,&locations) == XRT_LOCATION_OK);
    Clock clock = {.now=10 * MS};
    XrtExecutionFailure failure = {0};
    CHECK(run_embedded(locations,&failure,timeout_contract,&clock) == XRT_EXECUTION_COMPLETED);
    xrt_locations_release(locations);
}

int main(int argc, char **argv) {
    if (vm_death_child(argc, argv)) {
        if (!strcmp(vm_death_name,"timeout_contract")) task_timeout_contract_test();
        else sleep_contract_test();
        return 2;
    }
    task_timeout_contract_test();
    sleep_contract_test();
    XrtBillingOwner *billing = NULL;
    OK(xrt_billing_owner_new(NULL, SIZE_MAX, &billing));
    XrtBillingStats initial = xrt_billing_owner_stats(billing);
    XrtValueRoot values = {0};
    XrtScheduler scheduler = {.values=&values, .billing=billing};
    OK(xrt_sched_init(&scheduler));
    Clock clock = {.now=123*MS+421};
    OK(xrt_sched_timer_clock(&scheduler, (XrtTimerClock){read_time, sleep_time, &clock}));
    XrtTimerEntry empty = {0};
    Observation o = {.clock=&clock};
    uint64_t generation = 0;
    xrt_billing_owner_fail_after(billing, 0);
    CHECK(xrt_sched_timer_arm_wake(&scheduler, &empty, 1, mark, &o, &generation) == XRT_MANAGED_OOM);
    CHECK(!empty.wheel && !generation && !xrt_sched_timer_pending(&scheduler) && !o.calls);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    tick_boundaries(&scheduler, &clock);
    bounds_and_budget(&scheduler, &clock);
    locked_entries_take_the_lock(&scheduler, &clock);
    failures_and_shutdown(&scheduler, &clock);
    scheduler = (XrtScheduler){.values=&values, .billing=billing};
    OK(xrt_sched_init(&scheduler));
    OK(xrt_sched_timer_clock(&scheduler, (XrtTimerClock){read_time, sleep_time, &clock}));
    due_after_cascade(&scheduler,&clock);
    XrtTaskHandle input = 0, pending = 0;
    OK(sched_spawn(&scheduler,timeout_start_queued_value,&clock,0,NULL,0,&input));
    OK(xrt_sched_task_timeout(&scheduler,input,100,1,&pending));
    CHECK(pending);
    xrt_sched_dispose(&scheduler);
    /* A handle outlives the scheduler of its task. */
    xrt_managed_drop(input);
    xrt_managed_drop(pending);
    XrtBillingStats final = xrt_billing_owner_stats(billing);
    CHECK(final.blocks == initial.blocks && final.bytes == initial.bytes);
    xrt_billing_owner_drop(billing);
    return 0;
}
